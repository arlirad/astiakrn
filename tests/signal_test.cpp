#include <astia/api/signal.h>
#include <astia/arch/context.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/shptr.hpp>

#include "../src/proc/process.hpp"
#include "../src/proc/signal_info.hpp"
#include "../src/proc/signal_permission.hpp"
#include "../src/proc/signal_waiter_registry.hpp"
#include "../src/proc/thread.hpp"
#include "support/test.hpp"

#include <signal.hpp>

namespace astia::arch {
    struct context {};

    context* context_create() {
        return nullptr;
    }

    void context_destroy(context*) {}
} // namespace astia::arch

namespace astia::mm::heap {
    void free(void*) {}
} // namespace astia::mm::heap

namespace astia::proc {
    mm::shptr<thread> process::take_thread(thread*) {
        return {};
    }

    void process::release_thread_stack(thread*) {}

    void defer_dead_thread(const mm::shptr<thread>&) {}
} // namespace astia::proc

namespace {
    astia::mm::shptr<astia::proc::thread> make_waiter(astia::proc::tid_t id) {
        return astia::mm::shptr<astia::proc::thread>(
            new astia::proc::thread(nullptr, id));
    }
} // namespace

ASTIA_TEST(signal_state_queues_and_masks_signals) {
    astia::signal_state state;

    ASTIA_CHECK(state.send(astia::signal_number::int_));
    ASTIA_CHECK(state.send(astia::signal_number::term));
    state.block(astia::signal_bit(astia::signal_number::int_));
    ASTIA_CHECK(state.take_unblocked() == astia::signal_number::term);
    ASTIA_CHECK(state.take_unblocked() == static_cast<astia::signal_number>(0));
    state.unblock(astia::signal_bit(astia::signal_number::int_));
    ASTIA_CHECK(state.take_unblocked() == astia::signal_number::int_);
}

ASTIA_TEST(signal_state_coalesces_repeated_sends_to_the_last_payload) {
    astia::signal_state state;
    astia::signal_info  first{0, 0, ASTIA_SI_USER, 10, 1, 0, 0};
    astia::signal_info  second{0, 0, ASTIA_SI_USER, 20, 2, 0, 0};
    astia::signal_info  observed{};

    ASTIA_CHECK(state.send(astia::signal_number::usr1, first));
    ASTIA_CHECK(state.send(astia::signal_number::usr1, second));
    ASTIA_CHECK(state.pending() == astia::signal_bit(astia::signal_number::usr1));

    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == astia::signal_number::usr1);
    ASTIA_CHECK(observed.pid == second.pid);
    ASTIA_CHECK(observed.uid == second.uid);
    ASTIA_CHECK(state.pending() == 0);
    ASTIA_CHECK(state.take_unblocked() == static_cast<astia::signal_number>(0));
}

ASTIA_TEST(signal_state_selects_the_lowest_pending_number_first) {
    astia::signal_state state;

    ASTIA_CHECK(state.send(astia::signal_number::usr2));
    ASTIA_CHECK(state.send(astia::signal_number::usr1));

    ASTIA_CHECK(state.take_unblocked() == astia::signal_number::usr1);
    ASTIA_CHECK(state.take_unblocked() == astia::signal_number::usr2);
    ASTIA_CHECK(state.take_unblocked() == static_cast<astia::signal_number>(0));
}

ASTIA_TEST(signal_state_reports_only_unblocked_fatal_defaults) {
    astia::signal_state state;

    ASTIA_CHECK(state.pending_fatal_default_for(0) ==
                static_cast<astia::signal_number>(0));

    ASTIA_CHECK(state.send(astia::signal_number::chld));
    ASTIA_CHECK(state.pending_fatal_default_for(0) ==
                static_cast<astia::signal_number>(0));

    ASTIA_CHECK(state.send(astia::signal_number::term));
    ASTIA_CHECK(state.pending_fatal_default_for(0) == astia::signal_number::term);
    ASTIA_CHECK(state.pending_fatal_default_for(astia::signal_bit(
                    astia::signal_number::term)) == static_cast<astia::signal_number>(0));

    const auto handler = reinterpret_cast<astia::signal_handler>(0x400123);

    ASTIA_CHECK(state.disposition(astia::signal_number::term,
                                  {astia::signal_action::handler, handler}));
    ASTIA_CHECK(state.pending_fatal_default_for(0) ==
                static_cast<astia::signal_number>(0));

    ASTIA_CHECK(state.send(astia::signal_number::segv));
    ASTIA_CHECK(state.pending_fatal_default_for(0) == astia::signal_number::segv);

    ASTIA_CHECK(state.disposition(astia::signal_number::segv,
                                  {astia::signal_action::ignore, nullptr}));
    ASTIA_CHECK(state.pending_fatal_default_for(0) ==
                static_cast<astia::signal_number>(0));
}

ASTIA_TEST(signal_state_eintr_predicate_honours_restart_and_ignore) {
    astia::signal_state state;

    const auto handler = reinterpret_cast<astia::signal_handler>(0x400123);

    ASTIA_CHECK(state.disposition(astia::signal_number::usr1,
                                  {astia::signal_action::handler, handler}));
    ASTIA_CHECK(state.send_pending(astia::signal_number::usr1));
    ASTIA_CHECK(state.has_unblocked_eintr_for(0));
    ASTIA_CHECK(
        !state.has_unblocked_eintr_for(astia::signal_bit(astia::signal_number::usr1)));

    astia::signal_disposition restarting{astia::signal_action::handler, handler};

    restarting.flags = ASTIA_SA_RESTART;

    ASTIA_CHECK(state.disposition(astia::signal_number::usr1, restarting));
    ASTIA_CHECK(!state.has_unblocked_eintr_for(0));
    ASTIA_CHECK(state.has_unblocked_interrupting_for(0));

    ASTIA_CHECK(state.disposition(astia::signal_number::usr2,
                                  {astia::signal_action::ignore, nullptr}));
    ASTIA_CHECK(state.send_pending(astia::signal_number::usr2));
    ASTIA_CHECK(!state.has_unblocked_eintr_for(0));
}

ASTIA_TEST(signal_state_sigwait_consumes_only_matching_signal) {
    astia::signal_state state;

    ASTIA_CHECK(state.send(astia::signal_number::int_));
    ASTIA_CHECK(state.send(astia::signal_number::usr1));
    ASTIA_CHECK(state.take_matching(astia::signal_bit(astia::signal_number::usr1)) ==
                astia::signal_number::usr1);
    ASTIA_CHECK(state.pending() == astia::signal_bit(astia::signal_number::int_));
    ASTIA_CHECK(state.take_matching(astia::signal_bit(astia::signal_number::usr1)) ==
                static_cast<astia::signal_number>(0));
}

ASTIA_TEST(signal_state_fork_inherits_dispositions_without_pending) {
    astia::signal_state parent;
    astia::signal_state child;
    const auto          handler = reinterpret_cast<astia::signal_handler>(0x400123);

    ASTIA_CHECK(parent.disposition(astia::signal_number::usr1,
                                   {astia::signal_action::handler, handler, 0x12, 0x34}));
    ASTIA_CHECK(parent.disposition(astia::signal_number::usr2,
                                   {astia::signal_action::ignore, nullptr}));
    ASTIA_CHECK(parent.send(astia::signal_number::usr1));
    child.inherit_dispositions_from(parent);

    const auto inherited_handler = child.disposition(astia::signal_number::usr1);

    ASTIA_CHECK(inherited_handler.action == astia::signal_action::handler);
    ASTIA_CHECK(inherited_handler.handler == handler);
    ASTIA_CHECK(inherited_handler.restorer == 0x12);
    ASTIA_CHECK(inherited_handler.mask == 0x34);
    ASTIA_CHECK(child.disposition(astia::signal_number::usr2).action ==
                astia::signal_action::ignore);
    ASTIA_CHECK(child.pending() == 0);
}

ASTIA_TEST(signal_state_exec_resets_caught_and_preserves_ignored) {
    astia::signal_state state;
    const auto          handler = reinterpret_cast<astia::signal_handler>(0x400123);

    ASTIA_CHECK(state.disposition(astia::signal_number::usr1,
                                  {astia::signal_action::handler, handler}));
    ASTIA_CHECK(state.disposition(astia::signal_number::usr2,
                                  {astia::signal_action::ignore, nullptr}));
    state.reset_caught_for_exec();

    ASTIA_CHECK(state.disposition(astia::signal_number::usr1).action ==
                astia::signal_action::default_action);
    ASTIA_CHECK(state.disposition(astia::signal_number::usr2).action ==
                astia::signal_action::ignore);
}

ASTIA_TEST(signal_state_repeated_wait_preserves_unmatched_signal) {
    astia::signal_state state;
    const auto          first  = astia::signal_bit(astia::signal_number::usr1);
    const auto          second = astia::signal_bit(astia::signal_number::usr2);

    ASTIA_CHECK(state.send(astia::signal_number::usr1));
    ASTIA_CHECK(state.send(astia::signal_number::usr2));
    ASTIA_CHECK(state.take_matching(second) == astia::signal_number::usr2);
    ASTIA_CHECK(state.pending() == first);
    ASTIA_CHECK(state.take_matching(second) == static_cast<astia::signal_number>(0));
    ASTIA_CHECK(state.take_matching(first) == astia::signal_number::usr1);
    ASTIA_CHECK(state.pending() == 0);
}

ASTIA_TEST(signal_state_ignore_discards_pending_instance) {
    astia::signal_state state;
    const auto          bit = astia::signal_bit(astia::signal_number::usr1);

    state.block(bit);
    ASTIA_CHECK(state.send(astia::signal_number::usr1));
    ASTIA_CHECK(state.pending() == bit);

    ASTIA_CHECK(state.change_disposition(astia::signal_number::usr1,
                                         {astia::signal_action::ignore, nullptr}));
    ASTIA_CHECK(state.pending() == 0);

    state.unblock(bit);
    ASTIA_CHECK(state.take_unblocked() == static_cast<astia::signal_number>(0));
    ASTIA_CHECK(state.pending() == 0);
}

ASTIA_TEST(signal_state_handler_after_pending_still_delivers) {
    astia::signal_state state;
    const auto          bit     = astia::signal_bit(astia::signal_number::usr1);
    const auto          handler = reinterpret_cast<astia::signal_handler>(0x400123);

    state.block(bit);
    ASTIA_CHECK(state.send(astia::signal_number::usr1));
    ASTIA_CHECK(state.change_disposition(astia::signal_number::usr1,
                                         {astia::signal_action::handler, handler}));
    ASTIA_CHECK(state.pending() == bit);

    state.unblock(bit);
    ASTIA_CHECK(state.take_unblocked() == astia::signal_number::usr1);
    ASTIA_CHECK(state.pending() == 0);
}

ASTIA_TEST(signal_state_ignore_without_pending_is_a_noop) {
    astia::signal_state state;
    const auto          bit = astia::signal_bit(astia::signal_number::usr2);

    ASTIA_CHECK(state.change_disposition(astia::signal_number::usr2,
                                         {astia::signal_action::ignore, nullptr}));
    state.unblock(bit);
    ASTIA_CHECK(state.pending() == 0);
    ASTIA_CHECK(state.take_unblocked() == static_cast<astia::signal_number>(0));
}

ASTIA_TEST(signal_state_ignore_discards_only_the_named_signal) {
    astia::signal_state state;
    const auto          first  = astia::signal_bit(astia::signal_number::usr1);
    const auto          second = astia::signal_bit(astia::signal_number::usr2);

    state.block(first | second);
    ASTIA_CHECK(state.send(astia::signal_number::usr1));
    ASTIA_CHECK(state.send(astia::signal_number::usr2));

    ASTIA_CHECK(state.change_disposition(astia::signal_number::usr1,
                                         {astia::signal_action::ignore, nullptr}));
    ASTIA_CHECK(state.pending() == second);

    state.unblock(first | second);
    ASTIA_CHECK(state.take_unblocked() == astia::signal_number::usr2);
    ASTIA_CHECK(state.pending() == 0);
}

ASTIA_TEST(signal_state_ignore_discards_every_coalesced_instance) {
    astia::signal_state state;
    const auto          bit = astia::signal_bit(astia::signal_number::usr1);

    state.block(bit);
    ASTIA_CHECK(state.send(astia::signal_number::usr1));
    ASTIA_CHECK(state.send(astia::signal_number::usr1));

    ASTIA_CHECK(state.change_disposition(astia::signal_number::usr1,
                                         {astia::signal_action::ignore, nullptr}));
    ASTIA_CHECK(state.pending() == 0);

    state.unblock(bit);
    ASTIA_CHECK(state.take_matching(bit) == static_cast<astia::signal_number>(0));
}

ASTIA_TEST(signal_state_default_disposition_keeps_pending_instance) {
    astia::signal_state state;
    const auto          bit     = astia::signal_bit(astia::signal_number::usr1);
    const auto          handler = reinterpret_cast<astia::signal_handler>(0x400123);

    ASTIA_CHECK(state.disposition(astia::signal_number::usr1,
                                  {astia::signal_action::handler, handler}));
    state.block(bit);
    ASTIA_CHECK(state.send(astia::signal_number::usr1));

    ASTIA_CHECK(state.change_disposition(astia::signal_number::usr1, {}));
    ASTIA_CHECK(state.pending() == bit);
}

ASTIA_TEST(fault_takes_default_action_when_its_signal_is_blocked) {
    using namespace astia;

    signal_disposition handled{};

    handled.action = signal_action::handler;

    const signal_mask segv = signal_bit(signal_number::segv);
    const signal_mask usr1 = signal_bit(signal_number::usr1);

    // Unblocked: the handler runs.
    ASTIA_CHECK(!fault_takes_default_action(handled, 0, signal_number::segv));
    // Blocked - the automatic mask while its own handler runs: default action.
    ASTIA_CHECK(fault_takes_default_action(handled, segv, signal_number::segv));
    // Some other blocked signal does not deflect this fault.
    ASTIA_CHECK(!fault_takes_default_action(handled, usr1, signal_number::segv));

    // Defaulted or ignored fault signals are fatal regardless of the mask.
    ASTIA_CHECK(fault_takes_default_action({}, 0, signal_number::segv));

    signal_disposition ignored{};

    ignored.action = signal_action::ignore;

    ASTIA_CHECK(fault_takes_default_action(ignored, 0, signal_number::segv));

    // SA_NODEFER: the signal stays unblocked, but the chain of fault handler
    // frames is bounded.  The first re-entry is allowed (Linux recurses too);
    // once max_nested_fault_deliveries frames are active the next fault is
    // fatal.
    ASTIA_CHECK(max_nested_fault_deliveries >= 2);
    ASTIA_CHECK(!fault_takes_default_action(handled, 0, signal_number::segv, 0));
    ASTIA_CHECK(!fault_takes_default_action(handled, 0, signal_number::segv,
                                            max_nested_fault_deliveries - 1));
    ASTIA_CHECK(fault_takes_default_action(handled, 0, signal_number::segv,
                                           max_nested_fault_deliveries));
}

ASTIA_TEST(signal_frame_records_restore_the_depth_of_the_resumed_frame) {
    using namespace astia;

    signal_frame_records frames;

    // An ordinary handler, a fault handler inside it, and an ordinary signal
    // nested inside the fault handler.
    frames.enter(0x4000, false);
    frames.enter(0x3000, true);
    frames.enter(0x2000, false);

    ASTIA_CHECK(frames.fault_depth() == 1);

    // The nested ordinary sigreturn must not release the fault below it.
    frames.leave(0x2000);
    ASTIA_CHECK(frames.fault_depth() == 1);

    // A forged sigreturn of the fault frame's own context restores the depth
    // recorded after its delivery: the fault never releases itself.
    frames.leave(0x3000);
    ASTIA_CHECK(frames.fault_depth() == 1);

    // Unwinding to the outer ordinary frame restores the depth from before
    // the fault.
    frames.leave(0x4000);
    ASTIA_CHECK(frames.fault_depth() == 0);

    // A context that matches no record leaves the depth alone.
    frames.enter(0x1000, true);
    frames.leave(0x9999);
    ASTIA_CHECK(frames.fault_depth() == 1);
}

ASTIA_TEST(signal_frame_records_overflow_keeps_fault_frames_counted) {
    using namespace astia;

    signal_frame_records frames;

    for (u32 index = 0; index < signal_frame_records::capacity; ++index) {
        frames.enter(0x10000 + index * 0x100, index == 0);
    }

    ASTIA_CHECK(frames.fault_depth() == 1);

    // The record is full: this fault still counts, but its sigreturn is not
    // tracked and must not release anything.
    frames.enter(0x100, true);
    ASTIA_CHECK(frames.fault_depth() == 2);

    frames.leave(0x100);
    ASTIA_CHECK(frames.fault_depth() == 2);

    frames.reset();
    ASTIA_CHECK(frames.fault_depth() == 0);
}

ASTIA_TEST(signal_state_preserves_user_signal_metadata) {
    astia::signal_state state;
    astia::signal_info  sent{static_cast<astia::i32>(astia::signal_number::usr1),
                            0,
                            ASTIA_SI_USER,
                            123,
                            456,
                            0};
    astia::signal_info  observed{};

    ASTIA_CHECK(state.send(astia::signal_number::usr1, sent));
    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == astia::signal_number::usr1);
    ASTIA_CHECK(observed.signo == sent.signo);
    ASTIA_CHECK(observed.code == ASTIA_SI_USER);
    ASTIA_CHECK(observed.pid == 123);
    ASTIA_CHECK(observed.uid == 456);
}

ASTIA_TEST(signal_waiters_remain_registered_until_removed) {
    astia::proc::signal_waiter_registry waiters;
    auto                                first  = make_waiter(1);
    auto                                second = make_waiter(2);
    astia::proc::signal_wake            observed[2]{};

    ASTIA_CHECK(waiters.add(first));
    ASTIA_CHECK(waiters.add(first));
    ASTIA_CHECK(waiters.snapshot(observed, 2) == 1);
    ASTIA_CHECK(observed[0].value.get() == first.get());
    ASTIA_CHECK(waiters.add(second));
    ASTIA_CHECK(waiters.snapshot(observed, 2) == 2);

    astia::mm::shptr<astia::proc::thread> removed[2];

    ASTIA_CHECK(waiters.remove(first.get(), removed, 2) == 1);
    ASTIA_CHECK(waiters.snapshot(observed, 2) == 1);
    ASTIA_CHECK(observed[0].value.get() == second.get());
}

ASTIA_TEST(signal_waiters_expire_only_timed_entries) {
    astia::proc::signal_waiter_registry waiters;
    auto                                timed = make_waiter(1);
    auto                                plain = make_waiter(2);
    astia::proc::signal_wake            expired[2]{};

    ASTIA_CHECK(waiters.add(timed, true, 10));
    ASTIA_CHECK(waiters.add(plain));
    ASTIA_CHECK(waiters.expire(9, expired, 2) == 0);
    ASTIA_CHECK(waiters.expire(10, expired, 2) == 1);
    ASTIA_CHECK(expired[0].value.get() == timed.get());
    ASTIA_CHECK(waiters.timed_out(timed.get()));
    ASTIA_CHECK(waiters.expire(11, expired, 2) == 0);
    ASTIA_CHECK(!waiters.timed_out(plain.get()));
}

ASTIA_TEST(signal_waiters_publish_wakes_before_blocking) {
    astia::proc::signal_waiter_registry waiters;
    auto                                first = make_waiter(1);
    astia::proc::signal_wake            wake_list[1]{};

    ASTIA_CHECK(waiters.add(first));
    ASTIA_CHECK(waiters.wake(wake_list, 1) == 1);
    ASTIA_CHECK(wake_list[0].value.get() == first.get());
    ASTIA_CHECK(waiters.registration_current(wake_list[0].registration, first.get()));
    ASTIA_CHECK(waiters.consume_wake(first.get()));
    ASTIA_CHECK(!waiters.consume_wake(first.get()));
}

ASTIA_TEST(signal_state_sigwait_restores_mask_and_preserves_pending_signal) {
    astia::signal_state state;
    const auto          prior  = astia::signal_bit(astia::signal_number::term);
    const auto          waited = astia::signal_bit(astia::signal_number::usr1);

    state.set_blocked(prior);
    ASTIA_CHECK(state.send(astia::signal_number::int_));
    ASTIA_CHECK(state.send(astia::signal_number::usr1));
    state.block(waited);
    ASTIA_CHECK(state.blocked() == (prior | waited));
    ASTIA_CHECK(state.take_matching(waited) == astia::signal_number::usr1);
    ASTIA_CHECK(state.pending() == astia::signal_bit(astia::signal_number::int_));
    state.set_blocked(prior);
    ASTIA_CHECK(state.blocked() == prior);
    ASTIA_CHECK(state.take_unblocked() == astia::signal_number::int_);
}

ASTIA_TEST(signal_state_default_sigchld_does_not_interrupt_waiters) {
    astia::signal_state state;

    ASTIA_CHECK(state.send(astia::signal_number::chld));
    ASTIA_CHECK(!state.has_unblocked_interrupting());
    ASTIA_CHECK(state.send(astia::signal_number::alrm));
    ASTIA_CHECK(state.has_unblocked_interrupting());
}

ASTIA_TEST(signal_state_alarm_respects_ignore_and_block_mask) {
    astia::signal_state state;

    ASTIA_CHECK(state.disposition(astia::signal_number::alrm,
                                  {astia::signal_action::ignore, nullptr}));
    ASTIA_CHECK(state.send(astia::signal_number::alrm));
    ASTIA_CHECK(!state.has_unblocked_interrupting());

    astia::signal_state blocked;

    blocked.block(astia::signal_bit(astia::signal_number::alrm));
    ASTIA_CHECK(blocked.send(astia::signal_number::alrm));
    ASTIA_CHECK(!blocked.has_unblocked_interrupting());
    blocked.unblock(astia::signal_bit(astia::signal_number::alrm));
    ASTIA_CHECK(blocked.has_unblocked_interrupting());
}

ASTIA_TEST(signal_realtime_namespace_matches_the_public_abi) {
    ASTIA_CHECK(ASTIA_SIGRTMIN == 34);
    ASTIA_CHECK(ASTIA_SIGRTMAX == 64);
    ASTIA_CHECK(astia::sigrtmin == ASTIA_SIGRTMIN);
    ASTIA_CHECK(astia::sigrtmax == ASTIA_SIGRTMAX);
    ASTIA_CHECK(astia::rt_signal_count == 31);
    ASTIA_CHECK(astia::rt_signal(0) == astia::signal_number::rtmin);
    ASTIA_CHECK(astia::rt_signal(astia::rt_signal_count - 1) ==
                astia::signal_number::rtmax);
    ASTIA_CHECK(astia::valid_signal(astia::signal_number::rtmin));
    ASTIA_CHECK(astia::valid_signal(astia::signal_number::rtmax));
    ASTIA_CHECK(!astia::valid_signal(static_cast<astia::signal_number>(32)));
    ASTIA_CHECK(!astia::valid_signal(static_cast<astia::signal_number>(33)));
    ASTIA_CHECK(!astia::valid_signal(static_cast<astia::signal_number>(65)));
    ASTIA_CHECK(astia::signal_bit(astia::signal_number::rtmin) == 0);
    ASTIA_CHECK(astia::rt_signal_bit(astia::signal_number::rtmin) == 1);
    ASTIA_CHECK(astia::rt_signal_bit(astia::signal_number::rtmax) == 0x40000000u);
    ASTIA_CHECK(astia::rt_signal_mask_all == 0x7fffffffu);
}

ASTIA_TEST(signal_state_queues_realtime_instances_fifo) {
    astia::signal_state state;
    const auto          rt = astia::rt_signal(0);

    const astia::signal_info first{0, 0, ASTIA_SI_QUEUE, 11, 100, 0, 0xaa, 0x1111};
    const astia::signal_info second{0, 0, ASTIA_SI_QUEUE, 22, 200, 0, 0xbb, 0x2222};
    astia::signal_info       observed{};

    ASTIA_CHECK(state.send(rt, first));
    ASTIA_CHECK(state.send(rt, second));
    ASTIA_CHECK(state.rt_pending() == astia::rt_signal_bit(rt));
    ASTIA_CHECK(state.pending() == 0);

    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == rt);
    ASTIA_CHECK(observed.signo == static_cast<astia::i32>(rt));
    ASTIA_CHECK(observed.pid == 11);
    ASTIA_CHECK(observed.uid == 100);
    ASTIA_CHECK(observed.addr == 0xaa);
    ASTIA_CHECK(observed.value == 0x1111);
    ASTIA_CHECK(state.rt_pending() == astia::rt_signal_bit(rt));

    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == rt);
    ASTIA_CHECK(observed.pid == 22);
    ASTIA_CHECK(observed.value == 0x2222);
    ASTIA_CHECK(state.rt_pending() == 0);
    ASTIA_CHECK(state.take_unblocked() == static_cast<astia::signal_number>(0));
}

ASTIA_TEST(signal_state_prioritises_the_lowest_realtime_number) {
    astia::signal_state state;
    const auto          high = astia::rt_signal(5);
    const auto          low  = astia::rt_signal(2);

    ASTIA_CHECK(state.send(high, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 55}));
    ASTIA_CHECK(state.send(low, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 22}));
    ASTIA_CHECK(state.send(high, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 66}));

    astia::signal_info observed{};

    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == low);
    ASTIA_CHECK(observed.value == 22);
    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == high);
    ASTIA_CHECK(observed.value == 55);
    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == high);
    ASTIA_CHECK(observed.value == 66);
}

ASTIA_TEST(signal_state_realtime_blocking_hides_and_keeps_instances) {
    astia::signal_state state;
    const auto          low  = astia::rt_signal(1);
    const auto          high = astia::rt_signal(7);

    ASTIA_CHECK(state.send(low, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 1}));
    ASTIA_CHECK(state.send(high, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 7}));

    state.block_rt(astia::rt_signal_bit(low));

    ASTIA_CHECK(state.rt_blocked() == astia::rt_signal_bit(low));
    ASTIA_CHECK(state.has_unblocked_pending());
    ASTIA_CHECK(state.has_pending_for(0, astia::rt_signal_bit(low)));
    ASTIA_CHECK(!state.has_pending_for(0, astia::rt_signal_bit(astia::rt_signal(2))));

    astia::signal_info observed{};

    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == high);
    ASTIA_CHECK(observed.value == 7);
    ASTIA_CHECK(state.rt_pending() == astia::rt_signal_bit(low));

    state.unblock_rt(astia::rt_signal_bit(low));
    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == low);
    ASTIA_CHECK(observed.value == 1);
    ASTIA_CHECK(state.rt_pending() == 0);
}

ASTIA_TEST(signal_state_realtime_wait_selects_matching_lowest) {
    astia::signal_state state;
    const auto          wanted = astia::rt_signal(4);
    const auto          other  = astia::rt_signal(1);
    astia::signal_info  observed{};

    // The wait loop checks take_matching before parking; an empty queue
    // reports 0 and keeps the waiter registered.
    ASTIA_CHECK(state.take_matching(0, astia::rt_signal_bit(wanted), &observed) ==
                static_cast<astia::signal_number>(0));

    ASTIA_CHECK(state.send(other, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 11}));
    ASTIA_CHECK(state.send(wanted, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 44}));

    ASTIA_CHECK(state.take_matching(0, astia::rt_signal_bit(wanted), &observed) ==
                wanted);
    ASTIA_CHECK(observed.value == 44);
    // A signal outside the requested set stays pending with its payload.
    ASTIA_CHECK(state.rt_pending() == astia::rt_signal_bit(other));

    ASTIA_CHECK(state.take_matching(0, astia::rt_signal_bit(wanted), &observed) ==
                static_cast<astia::signal_number>(0));
    ASTIA_CHECK(state.take_matching(0, astia::rt_signal_bit(other), &observed) == other);
    ASTIA_CHECK(observed.value == 11);
}

ASTIA_TEST(signal_state_realtime_ignore_discards_every_instance) {
    astia::signal_state state;
    const auto          rt = astia::rt_signal(9);

    for (astia::u32 i = 0; i < 3; ++i) {
        ASTIA_CHECK(state.send(rt, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, i}));
    }

    ASTIA_CHECK(state.rt_pending() == astia::rt_signal_bit(rt));
    ASTIA_CHECK(state.disposition(rt, {astia::signal_action::ignore, nullptr}));
    ASTIA_CHECK(state.rt_pending() == 0);
    ASTIA_CHECK(state.take_unblocked() == static_cast<astia::signal_number>(0));
}

ASTIA_TEST(signal_state_realtime_queue_is_bounded_and_reports_full) {
    astia::signal_state state;
    const auto          rt = astia::rt_signal(3);

    for (astia::u32 i = 0; i < astia::signal_state::queued_capacity; ++i) {
        ASTIA_CHECK(state.send(rt, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, i}));
    }

    ASTIA_CHECK(!state.send(rt, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 999}));

    astia::signal_info observed{};

    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == rt);
    ASTIA_CHECK(observed.value == 0);
    ASTIA_CHECK(state.send(rt, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 1234}));
    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == rt);
    ASTIA_CHECK(observed.value == 1);
}

ASTIA_TEST(signal_state_classic_outranks_realtime_and_keeps_the_queue) {
    astia::signal_state state;
    const auto          rt = astia::rt_signal(2);

    ASTIA_CHECK(state.send(astia::signal_number::term));
    ASTIA_CHECK(state.send(rt, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 22}));
    ASTIA_CHECK(state.send(rt, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 33}));

    astia::signal_info observed{};

    // A classic number is lower than every realtime number.
    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == astia::signal_number::term);
    ASTIA_CHECK(state.rt_pending() == astia::rt_signal_bit(rt));

    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == rt);
    ASTIA_CHECK(observed.value == 22);
    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == rt);
    ASTIA_CHECK(observed.value == 33);
    ASTIA_CHECK(state.rt_pending() == 0);
}

ASTIA_TEST(signal_state_blocks_the_classic_and_realtime_halves_independently) {
    astia::signal_state state;
    const auto          rt     = astia::rt_signal(3);
    const auto          rt_bit = astia::rt_signal_bit(rt);

    ASTIA_CHECK(state.send(astia::signal_number::usr1));
    ASTIA_CHECK(state.send(rt, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 7}));

    // Blocking the realtime half leaves the classic signal deliverable.
    state.block_rt(rt_bit);
    ASTIA_CHECK(state.blocked() == 0);
    ASTIA_CHECK(state.take_unblocked() == astia::signal_number::usr1);

    // And the reverse: the realtime queue is unaffected by a classic block.
    state.unblock_rt(rt_bit);
    state.block(astia::signal_bit(astia::signal_number::usr1));
    ASTIA_CHECK(state.send(astia::signal_number::usr1));
    ASTIA_CHECK(state.take_unblocked() == rt);

    state.unblock(astia::signal_bit(astia::signal_number::usr1));
    ASTIA_CHECK(state.take_unblocked() == astia::signal_number::usr1);
    ASTIA_CHECK(state.take_unblocked() == static_cast<astia::signal_number>(0));
}

ASTIA_TEST(signal_state_realtime_capacity_is_shared_across_numbers) {
    astia::signal_state state;
    const auto          low  = astia::rt_signal(1);
    const auto          high = astia::rt_signal(5);

    for (astia::u32 i = 0; i < astia::signal_state::queued_capacity; ++i) {
        const auto signal = (i % 2 == 0) ? low : high;

        ASTIA_CHECK(state.send(signal, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, i}));
    }

    // One queue per target, not one per signal number.
    ASTIA_CHECK(!state.send(astia::rt_signal(9), {}));
    // The classic half keeps its own bit and record while the queue is full.
    ASTIA_CHECK(state.send(astia::signal_number::int_));

    astia::signal_info observed{};

    // The classic instance is delivered first and leaves the queue full.
    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == astia::signal_number::int_);
    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == low);
    ASTIA_CHECK(observed.value == 0);
    // Taking one instance frees capacity for any realtime number.
    ASTIA_CHECK(state.send(astia::rt_signal(9), {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 999}));
}

ASTIA_TEST(signal_state_mixed_matching_wait_returns_each_payload) {
    astia::signal_state state;
    const auto          rt = astia::rt_signal(4);

    ASTIA_CHECK(state.send(rt, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 0x44}));
    ASTIA_CHECK(
        state.send(astia::signal_number::usr2, {0, 0, ASTIA_SI_USER, 7, 1, 0, 0, 0x22}));

    astia::signal_info observed{};

    // A classic match is taken first and leaves the realtime queue alone.
    ASTIA_CHECK(state.take_matching(astia::signal_bit(astia::signal_number::usr2),
                                    astia::rt_signal_bit(rt),
                                    &observed) == astia::signal_number::usr2);
    ASTIA_CHECK(observed.value == 0x22);
    ASTIA_CHECK(state.rt_pending() == astia::rt_signal_bit(rt));

    // A request that excludes the queued realtime number consumes nothing.
    ASTIA_CHECK(state.take_matching(0, astia::rt_signal_bit(astia::rt_signal(1)),
                                    &observed) == static_cast<astia::signal_number>(0));
    ASTIA_CHECK(state.rt_pending() == astia::rt_signal_bit(rt));

    ASTIA_CHECK(state.take_matching(0, astia::rt_signal_bit(rt), &observed) == rt);
    ASTIA_CHECK(observed.value == 0x44);
    ASTIA_CHECK(state.rt_pending() == 0);
}

ASTIA_TEST(signal_state_coalesces_classic_while_realtime_queues) {
    astia::signal_state state;
    const auto          rt = astia::rt_signal(3);

    ASTIA_CHECK(
        state.send(astia::signal_number::usr1, {0, 0, ASTIA_SI_USER, 1, 1, 0, 0, 11}));
    ASTIA_CHECK(
        state.send(astia::signal_number::usr1, {0, 0, ASTIA_SI_USER, 2, 2, 0, 0, 22}));
    ASTIA_CHECK(state.send(rt, {0, 0, ASTIA_SI_QUEUE, 3, 3, 0, 0, 33}));
    ASTIA_CHECK(state.send(rt, {0, 0, ASTIA_SI_QUEUE, 4, 4, 0, 0, 44}));

    astia::signal_info observed{};

    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == astia::signal_number::usr1);
    ASTIA_CHECK(observed.value == 22); // classic keeps only the last payload
    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == rt);
    ASTIA_CHECK(observed.value == 33); // realtime keeps every instance
    ASTIA_CHECK(state.take_unblocked(nullptr, &observed) == rt);
    ASTIA_CHECK(observed.value == 44);
}

ASTIA_TEST(signal_state_realtime_feeds_the_interrupt_and_fatal_predicates) {
    astia::signal_state state;
    const auto          rt      = astia::rt_signal(6);
    const auto          rt_bit  = astia::rt_signal_bit(rt);
    const auto          handler = reinterpret_cast<astia::signal_handler>(0x400123);

    ASTIA_CHECK(state.send(rt, {}));

    // Default realtime action terminates: interrupting and fatal.
    ASTIA_CHECK(state.has_unblocked_interrupting_for(0, 0));
    ASTIA_CHECK(state.has_unblocked_eintr_for(0, 0));
    ASTIA_CHECK(state.pending_fatal_default_for(0, 0) == rt);

    // Blocking the realtime half hides it from all three predicates.
    ASTIA_CHECK(!state.has_unblocked_interrupting_for(0, rt_bit));
    ASTIA_CHECK(!state.has_unblocked_eintr_for(0, rt_bit));
    ASTIA_CHECK(state.pending_fatal_default_for(0, rt_bit) ==
                static_cast<astia::signal_number>(0));

    // A plain handler interrupts with -EINTR and is not a fatal default.
    ASTIA_CHECK(state.disposition(rt, {astia::signal_action::handler, handler}));
    ASTIA_CHECK(state.has_unblocked_interrupting_for(0, 0));
    ASTIA_CHECK(state.has_unblocked_eintr_for(0, 0));
    ASTIA_CHECK(state.pending_fatal_default_for(0, 0) ==
                static_cast<astia::signal_number>(0));

    // SA_RESTART suppresses only the -EINTR predicate.
    ASTIA_CHECK(state.disposition(
        rt, {astia::signal_action::handler, handler, 0, 0, 0, ASTIA_SA_RESTART}));
    ASTIA_CHECK(state.has_unblocked_interrupting_for(0, 0));
    ASTIA_CHECK(!state.has_unblocked_eintr_for(0, 0));

    // SIG_IGN drops the queued instance; a later send queues nothing.
    ASTIA_CHECK(state.disposition(rt, {astia::signal_action::ignore, nullptr}));
    ASTIA_CHECK(state.send(rt, {}));
    ASTIA_CHECK(state.rt_pending() == 0);
    ASTIA_CHECK(!state.has_unblocked_interrupting_for(0, 0));
}

ASTIA_TEST(signal_state_fork_and_exec_treat_realtime_dispositions_like_classic) {
    astia::signal_state parent;
    const auto          handled = astia::rt_signal(8);
    const auto          ignored = astia::rt_signal(9);
    const auto          handler = reinterpret_cast<astia::signal_handler>(0x400123);

    ASTIA_CHECK(parent.disposition(handled, {astia::signal_action::handler, handler}));
    ASTIA_CHECK(parent.disposition(ignored, {astia::signal_action::ignore, nullptr}));
    ASTIA_CHECK(parent.send(handled, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 1}));

    astia::signal_state child;

    child.inherit_dispositions_from(parent);

    ASTIA_CHECK(child.disposition(handled).action == astia::signal_action::handler);
    ASTIA_CHECK(child.disposition(ignored).action == astia::signal_action::ignore);
    // Pending instances are per-process state and never inherited.
    ASTIA_CHECK(child.rt_pending() == 0);

    // exec resets a caught realtime disposition, keeps an ignored one, and
    // leaves pending instances queued.
    parent.reset_caught_for_exec();
    ASTIA_CHECK(parent.disposition(handled).action ==
                astia::signal_action::default_action);
    ASTIA_CHECK(parent.disposition(ignored).action == astia::signal_action::ignore);
    ASTIA_CHECK(parent.rt_pending() == astia::rt_signal_bit(handled));
}

ASTIA_TEST(signal_frame_records_round_trip_the_realtime_mask) {
    astia::signal_frame_records records;
    const astia::rt_signal_mask first  = astia::rt_signal_bit(astia::rt_signal(2));
    const astia::rt_signal_mask second = astia::rt_signal_bit(astia::rt_signal(7));

    records.enter(0x1000, false, first);
    records.enter(0x2000, false, second);
    ASTIA_CHECK(records.fault_depth() == 0);

    astia::rt_signal_mask restored = 0;

    ASTIA_CHECK(records.leave(0x2000, &restored));
    ASTIA_CHECK(restored == second);
    ASTIA_CHECK(records.leave(0x1000, &restored));
    ASTIA_CHECK(restored == first);
    ASTIA_CHECK(!records.leave(0x3000, &restored));
    ASTIA_CHECK(restored == first); // an untracked context writes nothing
}

ASTIA_TEST(signal_state_realtime_masks_drop_bits_outside_the_namespace) {
    astia::signal_state state;

    state.block_rt(~astia::rt_signal_mask{0});
    ASTIA_CHECK(state.rt_blocked() == astia::rt_signal_mask_all);

    state.set_rt_blocked(astia::rt_signal_mask{1} << 31);
    ASTIA_CHECK(state.rt_blocked() == 0);

    state.set_rt_blocked(astia::rt_signal_mask_all | (astia::rt_signal_mask{1} << 31));
    ASTIA_CHECK(state.rt_blocked() == astia::rt_signal_mask_all);

    state.unblock_rt(~astia::rt_signal_mask{0});
    ASTIA_CHECK(state.rt_blocked() == 0);
}

ASTIA_TEST(realtime_namespace_helpers_pin_the_range) {
    using astia::signal_number;

    ASTIA_CHECK(astia::sigrtmin == 34);
    ASTIA_CHECK(astia::sigrtmax == 64);
    ASTIA_CHECK(astia::rt_signal_count == 31);
    ASTIA_CHECK(astia::rt_signal_mask_all == 0x7fffffffu);

    ASTIA_CHECK(!astia::is_rt_signal(static_cast<signal_number>(31)));
    ASTIA_CHECK(!astia::is_rt_signal(static_cast<signal_number>(32)));
    ASTIA_CHECK(!astia::is_rt_signal(static_cast<signal_number>(33)));
    ASTIA_CHECK(astia::is_rt_signal(astia::rt_signal(0)));
    ASTIA_CHECK(astia::is_rt_signal(astia::rt_signal(30)));
    ASTIA_CHECK(!astia::is_rt_signal(astia::rt_signal(31)));

    ASTIA_CHECK(astia::rt_signal(0) == signal_number::rtmin);
    ASTIA_CHECK(astia::rt_signal(30) == signal_number::rtmax);

    // The two halves never share a bit: a realtime number has no classic bit
    // and a classic number has no realtime bit.
    ASTIA_CHECK(astia::signal_bit(astia::rt_signal(0)) == 0);
    ASTIA_CHECK(astia::rt_signal_bit(astia::signal_number::term) == 0);
    ASTIA_CHECK(astia::rt_signal_bit(astia::rt_signal(0)) == 1);
    ASTIA_CHECK(astia::rt_signal_bit(astia::rt_signal(30)) ==
                (astia::rt_signal_mask{1} << 30));

    ASTIA_CHECK(astia::lowest_rt_signal(0) == static_cast<signal_number>(0));
    ASTIA_CHECK(astia::lowest_rt_signal(astia::rt_signal_mask_all) ==
                astia::rt_signal(0));
}

ASTIA_TEST(signal_pending_exposure_intersects_blocked_masks_per_half) {
    astia::signal_state process_state;
    astia::signal_state thread_state;
    const auto          classic = astia::signal_number::usr2;
    const auto          rt      = astia::rt_signal(3);

    ASTIA_CHECK(process_state.send(classic));
    ASTIA_CHECK(process_state.send(rt, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 5}));

    const astia::signal_mask    classic_bit = astia::signal_bit(classic);
    const astia::rt_signal_mask rt_bit      = astia::rt_signal_bit(rt);

    // sigpending reports the intersection with the blocked set, per half.
    ASTIA_CHECK(((thread_state.pending() | process_state.pending()) &
                 thread_state.blocked()) == 0);
    ASTIA_CHECK(((thread_state.rt_pending() | process_state.rt_pending()) &
                 thread_state.rt_blocked()) == 0);

    thread_state.block(classic_bit);
    thread_state.block_rt(rt_bit);
    ASTIA_CHECK(((thread_state.pending() | process_state.pending()) &
                 thread_state.blocked()) == classic_bit);
    ASTIA_CHECK(((thread_state.rt_pending() | process_state.rt_pending()) &
                 thread_state.rt_blocked()) == rt_bit);

    // Presence only: more queued instances still expose one bit.
    ASTIA_CHECK(process_state.send(rt, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 6}));
    ASTIA_CHECK(process_state.send(rt, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 7}));
    ASTIA_CHECK(process_state.rt_pending() == rt_bit);

    // has_pending_for is the same union across both halves, per target.
    ASTIA_CHECK(process_state.has_pending_for(classic_bit, rt_bit));
    ASTIA_CHECK(!thread_state.has_pending_for(classic_bit, rt_bit));

    // Unblocking hides it from sigpending but does not consume it.
    thread_state.unblock(classic_bit);
    thread_state.unblock_rt(rt_bit);
    ASTIA_CHECK(((thread_state.pending() | process_state.pending()) &
                 thread_state.blocked()) == 0);
    ASTIA_CHECK(process_state.pending() == classic_bit);
    ASTIA_CHECK(process_state.rt_pending() == rt_bit);
}

ASTIA_TEST(signal_wait_timeout_sequence_expires_without_a_match) {
    astia::signal_state                 state;
    astia::proc::signal_waiter_registry waiters;
    auto                                self = make_waiter(7);
    astia::proc::signal_wake            observed[1]{};
    astia::signal_info                  info{};

    const astia::rt_signal_mask wanted = astia::rt_signal_bit(astia::rt_signal(4));

    ASTIA_CHECK(waiters.add(self, true, 100));

    // An unrelated instance neither matches the wait nor expires it.
    ASTIA_CHECK(state.send(astia::rt_signal(1), {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 11}));
    ASTIA_CHECK(state.take_matching(0, wanted, &info) ==
                static_cast<astia::signal_number>(0));
    ASTIA_CHECK(waiters.expire(99, observed, 1) == 0);
    ASTIA_CHECK(!waiters.timed_out(self.get()));

    // An unrelated unblocked signal is the -EINTR condition.
    ASTIA_CHECK(state.has_unblocked_interrupting_for(0, 0));

    // At the deadline the timed wait reports EAGAIN; the unrelated instance
    // is still queued with its payload.
    ASTIA_CHECK(waiters.expire(100, observed, 1) == 1);
    ASTIA_CHECK(observed[0].value.get() == self.get());
    ASTIA_CHECK(waiters.timed_out(self.get()));
    ASTIA_CHECK(state.take_matching(0, astia::rt_signal_bit(astia::rt_signal(1)),
                                    &info) == astia::rt_signal(1));
    ASTIA_CHECK(info.value == 11);
}

ASTIA_TEST(signal_wait_wake_then_take_removes_the_registration) {
    astia::signal_state                   state;
    astia::proc::signal_waiter_registry   waiters;
    auto                                  self = make_waiter(3);
    astia::proc::signal_wake              wake_list[1]{};
    astia::signal_info                    info{};
    astia::mm::shptr<astia::proc::thread> removed[1];
    const auto                            rt = astia::rt_signal(2);

    ASTIA_CHECK(waiters.add(self, true, 50));
    ASTIA_CHECK(state.take_matching(0, astia::rt_signal_bit(rt), &info) ==
                static_cast<astia::signal_number>(0));

    ASTIA_CHECK(state.send(rt, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 0xabc}));
    ASTIA_CHECK(waiters.wake(wake_list, 1) == 1);
    ASTIA_CHECK(waiters.registration_current(wake_list[0].registration, self.get()));
    ASTIA_CHECK(waiters.consume_wake(self.get()));
    ASTIA_CHECK(!waiters.consume_wake(self.get()));

    ASTIA_CHECK(state.take_matching(0, astia::rt_signal_bit(rt), &info) == rt);
    ASTIA_CHECK(info.value == 0xabc);
    ASTIA_CHECK(waiters.remove(self.get(), removed, 1) == 1);
    ASTIA_CHECK(waiters.snapshot(wake_list, 1) == 0);
}

ASTIA_TEST(signal_wait_scans_the_thread_queue_before_the_process_queue) {
    astia::signal_state thread_state;
    astia::signal_state process_state;
    const auto          rt = astia::rt_signal(5);
    astia::signal_info  info{};

    ASTIA_CHECK(thread_state.send(rt, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 55}));
    ASTIA_CHECK(process_state.send(rt, {0, 0, ASTIA_SI_QUEUE, 0, 0, 0, 0, 77}));

    ASTIA_CHECK(thread_state.take_matching(0, astia::rt_signal_bit(rt), &info) == rt);
    ASTIA_CHECK(info.value == 55);
    ASTIA_CHECK(process_state.rt_pending() == astia::rt_signal_bit(rt));
    ASTIA_CHECK(process_state.take_matching(0, astia::rt_signal_bit(rt), &info) == rt);
    ASTIA_CHECK(info.value == 77);
}

ASTIA_TEST(signal_permission_matches_process_credentials) {
    ASTIA_CHECK(astia::proc::signal_permission(1, 1, 0, 0) == false);
    ASTIA_CHECK(astia::proc::signal_permission(1, 1, 1, 0));
    ASTIA_CHECK(astia::proc::signal_permission(1, 1, 0, 1));
    ASTIA_CHECK(astia::proc::signal_permission(0, 1, 0, 1));
    ASTIA_CHECK(astia::proc::signal_permission(1, 0, 0, 0));
}

ASTIA_TEST(signal_all_skips_init_and_caller_but_reaches_siblings) {
    using astia::proc::signal_all_target_eligible;

    const auto caller  = astia::pid_from_raw(7);
    const auto init    = astia::pid_from_raw(1);
    const auto sibling = astia::pid_from_raw(8);

    ASTIA_CHECK(!signal_all_target_eligible(true, init, caller));
    ASTIA_CHECK(!signal_all_target_eligible(true, caller, caller));
    ASTIA_CHECK(signal_all_target_eligible(true, sibling, caller));
    ASTIA_CHECK(!signal_all_target_eligible(false, sibling, caller));
}

ASTIA_TEST(signal_explicit_pid_one_keeps_permission_result) {
    ASTIA_CHECK(astia::proc::signal_permission(0, 0, 0, 0));
    ASTIA_CHECK(!astia::proc::signal_permission(1, 1, 0, 0));
}

ASTIA_TEST(signal_audience_filters_group_members) {
    using astia::proc::signal_audience;
    using astia::proc::signal_audience_status;

    signal_audience empty;

    ASTIA_CHECK(empty.status() == signal_audience_status::none);

    signal_audience denied;

    ASTIA_CHECK(!denied.admit(1, 1, 0, 0));
    ASTIA_CHECK(denied.status() == signal_audience_status::denied);

    signal_audience mixed;

    ASTIA_CHECK(mixed.admit(1, 1, 1, 1));
    ASTIA_CHECK(!mixed.admit(1, 1, 0, 0));
    ASTIA_CHECK(mixed.status() == signal_audience_status::allowed);

    signal_audience root;

    ASTIA_CHECK(root.admit(0, 0, 1, 1));
    ASTIA_CHECK(root.admit(0, 0, 0, 0));
    ASTIA_CHECK(root.status() == signal_audience_status::allowed);
}

ASTIA_TEST(signal_numbers_are_unique_and_sigaio_occupies_id16) {
    constexpr astia::signal_number identifiers[] = {
        astia::signal_number::hup,  astia::signal_number::int_,
        astia::signal_number::quit, astia::signal_number::ill,
        astia::signal_number::trap, astia::signal_number::abrt,
        astia::signal_number::bus,  astia::signal_number::fpe,
        astia::signal_number::kill, astia::signal_number::usr1,
        astia::signal_number::segv, astia::signal_number::usr2,
        astia::signal_number::pipe, astia::signal_number::alrm,
        astia::signal_number::term, astia::signal_number::aio,
        astia::signal_number::chld, astia::signal_number::cont,
        astia::signal_number::stop, astia::signal_number::tstp,
        astia::signal_number::ttin, astia::signal_number::ttou,
        astia::signal_number::urg,  astia::signal_number::xcpu,
        astia::signal_number::xfsz, astia::signal_number::vtalrm,
        astia::signal_number::prof, astia::signal_number::winch,
        astia::signal_number::io,   astia::signal_number::pwr,
        astia::signal_number::sys,
    };

    bool assigned[astia::signal_count]{};

    for (const auto identifier : identifiers) {
        const auto value = static_cast<astia::u8>(identifier);

        ASTIA_CHECK(value > 0 && value < astia::signal_count);
        ASTIA_CHECK(!assigned[value]);

        assigned[value] = true;
    }

    ASTIA_CHECK(assigned[16]);
    ASTIA_CHECK(!assigned[0]);
}

ASTIA_TEST(signal_sigaio_is_an_ordinary_signal_with_id16) {
    ASTIA_CHECK(static_cast<astia::u8>(astia::signal_number::aio) == 16);
    ASTIA_CHECK(static_cast<astia::u8>(astia::signal_number::io) == 29);
    ASTIA_CHECK(astia::signal_count == 32);
    ASTIA_CHECK(astia::valid_signal(astia::signal_number::aio));
    ASTIA_CHECK(astia::valid_signal(astia::signal_number::io));
    ASTIA_CHECK(astia::signal_bit(astia::signal_number::aio) ==
                (astia::signal_mask{1} << 16));
    ASTIA_CHECK(!astia::is_uncatchable(astia::signal_number::aio));
    ASTIA_CHECK(astia::default_action(astia::signal_number::aio) ==
                astia::signal_default::ignore);
    ASTIA_CHECK(astia::default_action(astia::signal_number::io) ==
                astia::signal_default::ignore);
}

ASTIA_TEST(signal_state_catches_and_masks_sigaio) {
    astia::signal_state state;
    const auto          handler = reinterpret_cast<astia::signal_handler>(0x400123);

    ASTIA_CHECK(state.disposition(astia::signal_number::aio,
                                  {astia::signal_action::handler, handler}));
    ASTIA_CHECK(state.disposition(astia::signal_number::io,
                                  {astia::signal_action::ignore, nullptr}));
    state.block(astia::signal_bit(astia::signal_number::aio));
    ASTIA_CHECK((state.blocked() & astia::signal_bit(astia::signal_number::aio)) != 0);
    ASTIA_CHECK(state.send(astia::signal_number::aio));
    ASTIA_CHECK(state.take_unblocked() == static_cast<astia::signal_number>(0));
    ASTIA_CHECK(state.take_matching(astia::signal_bit(astia::signal_number::aio)) ==
                astia::signal_number::aio);
}

ASTIA_TEST(signal_state_protects_uncatchable_signals) {
    astia::signal_state state;

    ASTIA_CHECK(!state.disposition(astia::signal_number::kill,
                                   {astia::signal_action::ignore, nullptr}));
    ASTIA_CHECK(!state.disposition(astia::signal_number::stop,
                                   {astia::signal_action::handler, nullptr}));
    state.block(~astia::signal_mask{});
    ASTIA_CHECK((state.blocked() & astia::signal_bit(astia::signal_number::kill)) == 0);
    ASTIA_CHECK((state.blocked() & astia::signal_bit(astia::signal_number::stop)) == 0);
}

ASTIA_TEST(signal_disposition_preserves_handler_mask_and_restorer) {
    astia::signal_state state;
    const auto          signal  = astia::signal_number::usr1;
    const auto          handler = reinterpret_cast<astia::signal_handler>(0x400123);
    const astia::signal_disposition installed{astia::signal_action::handler, handler,
                                              0x1357u, 0x2468u};

    ASTIA_CHECK(state.disposition(signal, installed));

    const auto observed = state.disposition(signal);

    ASTIA_CHECK(observed.action == astia::signal_action::handler);
    ASTIA_CHECK(observed.handler == handler);
    ASTIA_CHECK(observed.mask == 0x2468u);
    ASTIA_CHECK(observed.restorer == 0x1357u);
}

ASTIA_TEST(signal_default_actions_match_posix_categories) {
    ASTIA_CHECK(astia::default_action(astia::signal_number::term) ==
                astia::signal_default::terminate);
    ASTIA_CHECK(astia::default_action(astia::signal_number::segv) ==
                astia::signal_default::core);
    ASTIA_CHECK(astia::default_action(astia::signal_number::stop) ==
                astia::signal_default::stop);
    ASTIA_CHECK(astia::default_action(astia::signal_number::chld) ==
                astia::signal_default::ignore);
}

ASTIA_TEST(signal_info_initialization_covers_full_abi_storage) {
    const auto info = astia::proc::make_siginfo(11, 0, 1, 42, 1000, 7, 0x1234, 0x5678);

    ASTIA_CHECK(info.signo == 11);
    ASTIA_CHECK(info.errno_value == 0);
    ASTIA_CHECK(info.code == 1);
    ASTIA_CHECK(info.pid == 42);
    ASTIA_CHECK(info.uid == 1000);
    ASTIA_CHECK(info.status == 7);
    ASTIA_CHECK(info.addr == 0x1234);
    ASTIA_CHECK(info.value.sival_ptr == 0x5678);

    const auto* bytes = reinterpret_cast<const astia::u8*>(&info);

    bool covered[sizeof(astia_siginfo_t)]{};

    const auto cover = [&covered](astia::usz offset, astia::usz length) {
        for (astia::usz i = 0; i < length; ++i) {
            covered[offset + i] = true;
        }
    };

    cover(offsetof(astia_siginfo_t, signo), sizeof(info.signo));
    cover(offsetof(astia_siginfo_t, errno_value), sizeof(info.errno_value));
    cover(offsetof(astia_siginfo_t, code), sizeof(info.code));
    cover(offsetof(astia_siginfo_t, pid), sizeof(info.pid));
    cover(offsetof(astia_siginfo_t, uid), sizeof(info.uid));
    cover(offsetof(astia_siginfo_t, status), sizeof(info.status));
    cover(offsetof(astia_siginfo_t, addr), sizeof(info.addr));
    cover(offsetof(astia_siginfo_t, value), sizeof(info.value));

    for (astia::usz i = 0; i < sizeof(astia_siginfo_t); ++i) {
        ASTIA_CHECK(covered[i] || bytes[i] == 0);
    }
}

ASTIA_TEST(x86_64_signal_abi_keeps_register_order_and_frame_size) {
    ASTIA_CHECK(sizeof(astia_x86_64_signal_context_t) == 160 + 512);
    ASTIA_CHECK(alignof(astia_x86_64_signal_context_t) == 16);
    ASTIA_CHECK(offsetof(astia_x86_64_signal_context_t, rip) == 120);
    ASTIA_CHECK(offsetof(astia_x86_64_signal_context_t, rsp) == 128);
    ASTIA_CHECK(offsetof(astia_x86_64_signal_context_t, rflags) == 136);
    ASTIA_CHECK(offsetof(astia_x86_64_signal_context_t, fault_rip) == 152);
    ASTIA_CHECK(offsetof(astia_x86_64_signal_context_t, fx) == 160);
    ASTIA_CHECK(offsetof(astia_x86_64_signal_context_t, fx) % 16 == 0);
    ASTIA_CHECK(sizeof(astia_x86_64_fx_t) == 512);
    ASTIA_CHECK(offsetof(astia_x86_64_fx_t, mxcsr) == 24);
    ASTIA_CHECK(offsetof(astia_x86_64_fx_t, st) == 32);
    ASTIA_CHECK(offsetof(astia_x86_64_fx_t, xmm) == 160);
    ASTIA_CHECK(sizeof(astia_sigaction_t) == 32);
    ASTIA_CHECK(sizeof(astia_siginfo_t) == 40);
    ASTIA_CHECK(ASTIA_SA_NOCLDWAIT == 2);
    ASTIA_CHECK(ASTIA_SA_SIGINFO == 4);
    ASTIA_CHECK(ASTIA_SA_NOCLDSTOP == 8);
    ASTIA_CHECK(ASTIA_SA_NODEFER == 0x40000000);
    ASTIA_CHECK(ASTIA_SA_RESETHAND == 0x80000000u);
    ASTIA_CHECK(ASTIA_MAX_NESTED_FAULTS == astia::max_nested_fault_deliveries);
    ASTIA_CHECK(ASTIA_CLD_STOPPED == 5);
    ASTIA_CHECK(ASTIA_CLD_CONTINUED == 6);
}
