#!/bin/sh
set -eu

tool=${1:?tool path required}
work=${2:-${EXT4_INDEXED_DIR:-${TMPDIR:-/tmp}/astia-ext4-indexed}}

rm -rf "${work}"
mkdir -p "${work}"

main_root=$(mktemp -d)
deep_root=$(mktemp -d)
tea_root=$(mktemp -d)
unsigned_root=$(mktemp -d)
trap 'rm -rf "$main_root" "$deep_root" "$tea_root" "$unsigned_root"' EXIT

fail() {
    echo "$*" >&2
    exit 1
}

make_names() {
    count=$1
    file=$2

    awk -v count="$count" 'BEGIN {
        for (i = 0; i < count; i++) {
            n = 100 + (i % 101)
            s = sprintf("file-%03d-", i)

            while (length(s) < n)
                s = s "abcdefghijklmnopqrstuvwxyz"

            print substr(s, 1, n)
        }
    }' >"${file}"
}

populate() {
    rootdir=$1
    names=$2

    mkdir -p "$rootdir/big"

    while IFS= read -r name; do
        : >"$rootdir/big/$name"
    done <"${names}"

    printf 'indexed fixture known payload\n' >"$rootdir/big/known.txt"
}

make_names 120 "${work}/names.txt"
make_names 700 "${work}/deep-names.txt"

populate "$main_root" "${work}/names.txt"
populate "$deep_root" "${work}/deep-names.txt"
populate "$tea_root" "${work}/names.txt"
populate "$unsigned_root" "${work}/names.txt"

printf '\\xc3\\xa9-unsigned\n' >"${work}/unsigned-extra.txt"
: >"$unsigned_root/big/$(printf '\303\251-unsigned')"

main_image=${work}/indexed.img
main_output=${work}/indexed-out.img
deep_image=${work}/deep.img
deep_output=${work}/deep-out.img
tea_image=${work}/tea.img
tea_output=${work}/tea-out.img
unsigned_image=${work}/unsigned.img
unsigned_output=${work}/unsigned-out.img

E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 1024 \
    -d "$main_root" "$main_image" 16M
e2fsck -fn "$main_image"

E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 1024 \
    -d "$deep_root" "$deep_image" 16M
e2fsck -fn "$deep_image"

E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 1024 \
    -d "$tea_root" "$tea_image" 16M
tune2fs -E hash_alg=tea "$tea_image" >/dev/null
e2fsck -fn "$tea_image"

E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 1024 \
    -d "$unsigned_root" "$unsigned_image" 16M
tune2fs -E hash_alg=tea "$unsigned_image" >/dev/null
debugfs -w -R 'ssv flags 2' "$unsigned_image" >/dev/null 2>&1
e2fsck -fn "$unsigned_image"

index_fixture() {
    image=$1
    log=$2
    status=0

    e2fsck -fD -y "$image" >"$log" 2>&1 || status=$?
    cat "$log"

    if [ "$status" -gt 1 ]; then
        fail "e2fsck -fD exited ${status} while indexing ${image}"
    fi
}

index_fixture "$main_image" "${work}/index.log"
index_fixture "$deep_image" "${work}/deep-index.log"
index_fixture "$tea_image" "${work}/tea-index.log"
index_fixture "$unsigned_image" "${work}/unsigned-index.log"

read_flags() {
    debugfs -R "stat $2" "$1" 2>/dev/null |
        sed -n 's/.*Flags: *\(0x[0-9a-fA-F]*\).*/\1/p' | head -n 1
}

dump_htree() {
    debugfs -R "htree $2" "$1" >"$3" 2>&1 || {
        echo "debugfs htree $2 failed on $1" >&2
        cat "$3" >&2
        exit 1
    }

    cat "$3"

    if ! grep -q 'Root node dump' "$3" ||
        grep -q 'Not a hash-indexed directory' "$3"; then
        fail "$1:$2 is not a hash-indexed directory"
    fi
}

htree_field() {
    field=$1
    file=$2

    sed -n "s/.*${field} *: *\([0-9][0-9]*\).*/\1/p" "$file" | head -n 1
}

check_fixture() {
    image=$1
    path=$2
    log=$3
    minimum_depth=$4
    minimum_count=$5
    expected_version=$6
    flags=$(read_flags "$image" "$path")

    if [ -z "$flags" ]; then
        fail "could not read $path Flags from ${image}"
    fi

    if [ $((flags & 0x81000)) -ne $((0x81000)) ]; then
        fail "${image}:$path is not HTree-indexed (Flags: $flags)"
    fi

    dump_htree "$image" "$path" "$log"

    count=$(htree_field 'Number of entries (count)' "$log")
    depth=$(htree_field 'Indirect levels' "$log")
    version=$(htree_field 'Hash Version' "$log")

    if [ -z "$count" ] || [ "$count" -lt "$minimum_count" ]; then
        fail "${image}:$path has an implausible index count ${count}"
    fi

    if [ -z "$depth" ] || [ "$depth" -lt "$minimum_depth" ]; then
        fail "${image}:$path has an implausible index depth ${depth}"
    fi

    if [ "$version" != "$expected_version" ]; then
        fail "${image}:$path hash version ${version:-missing}, expected ${expected_version}"
    fi
}

check_fixture "$main_image" /big "${work}/main-htree.log" 0 2 1
check_fixture "$deep_image" /big "${work}/deep-htree.log" 1 1 1
check_fixture "$tea_image" /big "${work}/tea-htree.log" 0 2 2
check_fixture "$unsigned_image" /big "${work}/unsigned-htree.log" 0 2 2

launcher=${EXT4_INDEXED_VFS_LAUNCHER:-}
if [ -z "$launcher" ] && command -v setarch >/dev/null 2>&1; then
    launcher='setarch -R'
fi

sample_names() {
    image=$1
    out=$2
    status=0

    debugfs -R 'htree /big' "$image" 2>/dev/null |
        awk '
            /^Reading directory block / { block = $4; next }
            /^[0-9]+ 0x[0-9a-f]+-[0-9a-f]+ \([0-9]+\) / {
                if (block != "" && $4 != "." && $4 != ".." &&
                    !seen[block]++) {
                    print $4
                    count++
                }
            }
            END { exit count >= 2 ? 0 : 1 }
        ' >"$out" || status=$?

    if [ "$status" -ne 0 ]; then
        fail "could not collect lookup samples from ${image}"
    fi

    echo "collected $(wc -l <"$out") leaf samples from ${image}"
}

run_tool() {
    image=$1
    output=$2
    log=$3
    mode=${4:-indexed}
    samples=${5:-}
    status=0

    if [ -n "$samples" ]; then
        if [ -n "$launcher" ]; then
            env EXT4_INDEXED_SAMPLES="$samples" $launcher "$tool" "$image" \
                "$output" "$mode" >"$log" 2>&1 || status=$?
        else
            env EXT4_INDEXED_SAMPLES="$samples" "$tool" "$image" "$output" \
                "$mode" >"$log" 2>&1 || status=$?
        fi
    else
        if [ -n "$launcher" ]; then
            $launcher "$tool" "$image" "$output" "$mode" >"$log" 2>&1 ||
                status=$?
        else
            "$tool" "$image" "$output" "$mode" >"$log" 2>&1 || status=$?
        fi
    fi

    cat "$log"

    if [ "$status" -ne 0 ]; then
        fail "ext4 indexed-directory VFS tool failed for ${image}"
    fi

    if ! grep -qx 'OK' "$log"; then
        fail "ext4 indexed-directory VFS tool did not report OK for ${image}"
    fi

    if [ "$mode" = indexed ] && [ -n "$samples" ]; then
        hits=$(sed -n 's/^INDEXED_HITS *//p' "$log" | tail -n 1)

        case "$hits" in
        '' | *[!0-9]*)
            fail "ext4 indexed-directory VFS tool reported no INDEXED_HITS for ${image}"
            ;;
        esac

        if [ "$hits" -eq 0 ]; then
            fail "ext4 indexed-directory lookups never used the HTree for ${image}"
        fi
    fi
}

sample_names "$main_image" "${work}/main-samples.txt"
sample_names "$deep_image" "${work}/deep-samples.txt"
sample_names "$tea_image" "${work}/tea-samples.txt"
sample_names "$unsigned_image" "${work}/unsigned-samples.txt"

run_tool "$main_image" "$main_output" "${work}/main-tool.log" indexed \
    "${work}/main-samples.txt"
run_tool "$deep_image" "$deep_output" "${work}/deep-tool.log" indexed \
    "${work}/deep-samples.txt"
run_tool "$tea_image" "$tea_output" "${work}/tea-tool.log" indexed \
    "${work}/tea-samples.txt"
run_tool "$unsigned_image" "$unsigned_output" "${work}/unsigned-tool.log" \
    indexed "${work}/unsigned-samples.txt"

expected_names() {
    names=$1
    file=$2
    extra=$3

    {
        printf '.\n..\n'
        cat "$names"
        printf 'added.txt\nadded2.txt\nknown.txt\n'

        if [ -n "$extra" ]; then
            cat "$extra"
        fi

        i=0
        while [ "$i" -lt 200 ]; do
            printf 'new-%03d.txt\n' "$i"
            i=$((i + 1))
        done
    } | LC_ALL=C sort >"$file"
}

verify_output() {
    image=$1
    names=$2
    label=$3
    minimum_depth=$4
    minimum_count=$5
    extra=$6
    expected_version=$7
    status=0

    e2fsck -fn "$image" >"${work}/${label}-fsck.log" 2>&1 || status=$?
    cat "${work}/${label}-fsck.log"

    echo "e2fsck -fn ${image} exited ${status}"

    if [ "$status" -ne 0 ]; then
        fail "e2fsck -fn rejected ${label}"
    fi

    if ! grep -q 'Pass 5: Checking group summary information' \
        "${work}/${label}-fsck.log"; then
        fail "e2fsck did not complete directory checking (no pass 5) for ${label}"
    fi

    check_fixture "$image" /other/big "${work}/${label}-htree.log" \
        "$minimum_depth" "$minimum_count" "$expected_version"

    if ! debugfs -R 'stat /other/big' "$image" 2>/dev/null | grep -q '^Inode:'; then
        fail "renamed directory /other/big is missing from ${label}"
    fi

    if debugfs -R 'stat /big' "$image" 2>/dev/null | grep -q '^Inode:'; then
        fail "old path /big still exists in ${label}"
    fi

    debugfs -R 'ls -l /other/big' "$image" 2>/dev/null |
        awk '$1 != 0 && NF { print $NF }' | LC_ALL=C sort >"${work}/${label}-actual-names.txt"

    expected_names "$names" "${work}/${label}-expected-names.txt" "$extra"

    if ! cmp -s "${work}/${label}-actual-names.txt" \
        "${work}/${label}-expected-names.txt"; then
        echo "--- actual names ---"
        cat "${work}/${label}-actual-names.txt"
        echo "--- expected names ---"
        cat "${work}/${label}-expected-names.txt"
        fail "${label} directory listing does not match the expected entries"
    fi

    added=$(debugfs -R 'cat /other/big/added.txt' "$image" 2>/dev/null || true)

    if [ "$added" != 'added to indexed directory' ]; then
        fail "${label} /other/big/added.txt content mismatch"
    fi

    second=$(debugfs -R 'cat /other/big/added2.txt' "$image" 2>/dev/null || true)

    if [ "$second" != 'second indexed insertion' ]; then
        fail "${label} /other/big/added2.txt content mismatch"
    fi

    known=$(debugfs -R 'cat /other/big/known.txt' "$image" 2>/dev/null || true)

    if [ "$known" != 'indexed fixture known payload' ]; then
        fail "${label} /other/big/known.txt content mismatch"
    fi

    i=0
    while [ "$i" -lt 200 ]; do
        path=$(printf '/other/big/new-%03d.txt' "$i")
        expected=$(printf 'indexed payload %03d' "$i")
        actual=$(debugfs -R "cat $path" "$image" 2>/dev/null || true)

        if [ "$actual" != "$expected" ]; then
            fail "${label} ${path} content mismatch"
        fi

        i=$((i + 1))
    done
}

verify_output "$main_output" "${work}/names.txt" main 0 22 "" 1
verify_output "$deep_output" "${work}/deep-names.txt" deep 1 2 "" 1
verify_output "$tea_output" "${work}/names.txt" tea 0 22 "" 2
verify_output "$unsigned_output" "${work}/names.txt" unsigned 0 22 \
    "${work}/unsigned-extra.txt" 2

unlink_input=${work}/main-unlink.img
unlink_output=${work}/main-unlink-out.img
cp "$main_output" "$unlink_input"
run_tool "$unlink_input" "$unlink_output" "${work}/main-unlink-tool.log" \
    indexed-unlink

status=0
e2fsck -fn "$unlink_output" >"${work}/main-unlink-fsck.log" 2>&1 || status=$?
cat "${work}/main-unlink-fsck.log"
echo "e2fsck -fn ${unlink_output} exited ${status}"

if [ "$status" -ne 0 ]; then
    fail "e2fsck -fn rejected the indexed-unlink image"
fi

for victim in new-000.txt new-050.txt new-199.txt added.txt; do
    if debugfs -R "stat /other/big/${victim}" "$unlink_output" 2>/dev/null |
        grep -q '^Inode:'; then
        fail "${victim} survived the indexed unlink"
    fi
done

for survivor in new-001.txt new-100.txt new-198.txt known.txt; do
    if ! debugfs -R "stat /other/big/${survivor}" "$unlink_output" 2>/dev/null |
        grep -q '^Inode:'; then
        fail "${survivor} is missing after the indexed unlink"
    fi
done

find_free_inode() {
    image=$1
    total=$(debugfs -R 'show_super_stats' "$image" 2>/dev/null |
        sed -n 's/^Inode count: *\([0-9][0-9]*\).*/\1/p' | head -n 1)

    if [ -z "$total" ]; then
        fail "could not read the inode count from ${image}"
    fi

    candidate=$((total - 1))

    while [ "$candidate" -gt 10 ]; do
        kind=$(debugfs -R "stat <${candidate}>" "$image" 2>/dev/null |
            sed -n 's/^Inode: [0-9][0-9]* *Type: *\([a-z][a-z]*\).*/\1/p' |
            head -n 1)

        if [ -z "$kind" ] || [ "$kind" = bad ]; then
            echo "$candidate"

            return 0
        fi

        candidate=$((candidate - 1))
    done

    fail "could not find a free inode in ${image}"
}

rename_input=${work}/main-rename.img
rename_output=${work}/main-rename-out.img
cp "$main_output" "$rename_input"

free_inode=$(find_free_inode "$rename_input")
echo "using free inode ${free_inode} for the node_path miss check"

export EXT4_NODE_PATH_FREE_INODE="$free_inode"
run_tool "$rename_input" "$rename_output" "${work}/main-rename-tool.log" \
    indexed-rename
unset EXT4_NODE_PATH_FREE_INODE

status=0
e2fsck -fn "$rename_output" >"${work}/main-rename-fsck.log" 2>&1 || status=$?
cat "${work}/main-rename-fsck.log"
echo "e2fsck -fn ${rename_output} exited ${status}"

if [ "$status" -ne 0 ]; then
    fail "e2fsck -fn rejected the indexed-rename image"
fi

if ! grep -q 'Pass 5: Checking group summary information' \
    "${work}/main-rename-fsck.log"; then
    fail "e2fsck did not complete directory checking for the indexed-rename image"
fi

if ! grep -qx 'PATH_OK /other/leafdir2' "${work}/main-rename-tool.log"; then
    fail "node_path did not follow the renamed directory"
fi

if ! grep -qx 'NODE_PATH_MOVED /other/big/movein-dir' \
    "${work}/main-rename-tool.log"; then
    fail "node_path did not resolve the moved directory"
fi

if ! grep -qx 'NODE_PATH_GHOST -2' "${work}/main-rename-tool.log"; then
    fail "node_path did not reject the unlinked inode"
fi

check_fixture "$rename_output" /other/big "${work}/main-rename-htree.log" 0 22 1

assert_content() {
    image=$1
    path=$2
    expected=$3
    actual=$(debugfs -R "cat $path" "$image" 2>/dev/null || true)

    if [ "$actual" != "$expected" ]; then
        fail "${image}:${path} content mismatch"
    fi
}

assert_content "$rename_output" /other/big/outsider.txt \
    'outsider renamed into an indexed directory'
assert_content "$rename_output" /other/big/movein-dir/inside.txt \
    'inside the moved directory'
assert_content "$rename_output" /other/big/new-002.txt \
    'indexed fixture known payload'

if debugfs -R 'stat /other/big/known.txt' "$rename_output" 2>/dev/null |
    grep -q '^Inode:'; then
    fail "known.txt survived the indexed replacement rename"
fi

for path in /other/big/outsider.txt /other/big/movein-dir \
    /other/big/movein-dir/inside.txt /other/big/new-002.txt /other/leafdir2; do
    if ! debugfs -R "stat $path" "$rename_output" 2>/dev/null | grep -q '^Inode:'; then
        fail "${path} is missing from the indexed-rename image"
    fi
done

if debugfs -R 'stat /other/leafdir' "$rename_output" 2>/dev/null | grep -q '^Inode:'; then
    fail "the old leafdir name survived the rename"
fi

read_links() {
    debugfs -R "stat $2" "$1" 2>/dev/null |
        sed -n 's/.*Links: \([0-9][0-9]*\).*/\1/p' | head -n 1
}

same_input=${work}/main-same.img
same_setup=${work}/main-same-setup.img
same_output=${work}/main-same-out.img
cp "$main_output" "$same_input"
run_tool "$same_input" "$same_setup" "${work}/main-same-setup.log" same-parent-setup

links_before=$(read_links "$same_setup" /same)
run_tool "$same_setup" "$same_output" "${work}/main-same-replace.log" \
    same-parent-replace
links_after=$(read_links "$same_output" /same)

echo "same-parent /same Links: before ${links_before:-missing}, after ${links_after:-missing}"

if [ -z "$links_before" ] || [ -z "$links_after" ]; then
    fail "could not read the /same link count"
fi

# Replacing directory a over empty directory b deletes b, so the parent keeps
# one subdirectory (a under b's name) instead of two: exactly one link less.
if [ "$links_before" != 4 ]; then
    fail "unexpected /same link count ${links_before} before the replacement"
fi

if [ "$links_after" != 3 ]; then
    fail "same-parent replacement must drop one link: ${links_before} -> ${links_after}"
fi

subdirs=$(debugfs -R 'ls -l /same' "$same_output" 2>/dev/null |
    awk '$1 ~ /^[0-9]+$/ && $1 != 0 && $NF != "." && $NF != ".." { count++ }
         END { print count + 0 }')

if [ "$subdirs" != 1 ]; then
    fail "/same has ${subdirs} subdirectories after the replacement, expected 1"
fi

status=0
e2fsck -fn "$same_output" >"${work}/main-same-fsck.log" 2>&1 || status=$?
cat "${work}/main-same-fsck.log"
echo "e2fsck -fn ${same_output} exited ${status}"

if [ "$status" -ne 0 ]; then
    fail "e2fsck -fn rejected the same-parent replacement image"
fi

if ! grep -q 'Pass 5: Checking group summary information' \
    "${work}/main-same-fsck.log"; then
    fail "e2fsck did not complete directory checking for the same-parent image"
fi

printf 'ext4 indexed directory lookup test passed\n'
