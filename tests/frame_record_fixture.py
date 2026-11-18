"""Synthetic model of the frame event contract. Run with python -I -B.

Uses invented timestamps in monotonic nanoseconds. The collector is serial,
like the proposed single owner after the producer handoffs. This fixture does
not call Longshot, Vulkan, or any legacy consumer.
"""

from dataclasses import dataclass, field
import unittest


@dataclass(frozen=True)
class FrameKey:
    epoch: int
    frame_id: int


@dataclass(frozen=True)
class AttemptKey:
    parent: FrameKey
    output_ordinal: int
    attempt_ordinal: int


@dataclass(frozen=True)
class DriverPresent:
    generation: int
    present_id: int


@dataclass
class Attempt:
    begin_ns: int
    end_ns: int
    accepted: bool
    driver: DriverPresent | None = None
    wait_ns: tuple[int, int] | None = None
    display: tuple[int, str] | None = None


@dataclass
class Frame:
    stamps: dict[str, int] = field(default_factory=dict)
    submits: dict[int, int] = field(default_factory=dict)
    attempts: dict[AttemptKey, Attempt] = field(default_factory=dict)
    omitted: dict[int, str] = field(default_factory=dict)


def delta(start, end):
    if start is None or end is None or end < start:
        return None
    return end - start


def cadence_samples(observations):
    """Ordered (stream sequence, optional host ns) observations."""
    previous_seq, previous_ns = None, None
    samples = []
    for seq, ns in observations:
        if previous_seq is not None and seq == previous_seq + 1:
            interval = delta(previous_ns, ns)
            if interval is not None and interval > 0:
                samples.append(interval)
        previous_seq, previous_ns = seq, ns
    return samples


class Collector:
    def __init__(self, capacity=4):
        self.slots = [None] * capacity
        self.expired_or_duplicate = 0
        self.wait_samples = []

    def open(self, key):
        self.slots[key.frame_id % len(self.slots)] = (key, Frame())

    def get(self, key):
        slot = self.slots[key.frame_id % len(self.slots)]
        return slot[1] if slot is not None and slot[0] == key else None

    def stamp(self, key, name, ns):
        frame = self.get(key)
        if frame is None or name in frame.stamps:
            self.expired_or_duplicate += 1
            return False
        frame.stamps[name] = ns
        return True

    def submit_handoff(self, key, order, ns):
        frame = self.get(key)
        if frame is None or order in frame.submits:
            return False
        frame.submits[order] = ns
        return True

    def last_submit(self, key, closed_orders):
        """The submit owner supplies the closed set of associated orders."""
        frame = self.get(key)
        if frame is None or not closed_orders or frame.submits.keys() != set(closed_orders):
            return None
        return frame.submits[max(closed_orders)]

    def omit(self, key, output_ordinal, reason):
        frame = self.get(key)
        if frame is None or any(k.output_ordinal == output_ordinal and a.accepted
                                for k, a in frame.attempts.items()):
            return False
        frame.omitted[output_ordinal] = reason
        return True

    def queue_result(self, key, attempt):
        frame = self.get(key.parent)
        if frame is None or key in frame.attempts or key.output_ordinal in frame.omitted:
            return False
        if delta(attempt.begin_ns, attempt.end_ns) is None:
            return False
        if attempt.accepted and any(k.output_ordinal == key.output_ordinal and a.accepted
                                    for k, a in frame.attempts.items()):
            return False
        frame.attempts[key] = attempt
        return True

    def wait_returned(self, key, driver, wait_begin_ns, return_ns):
        frame = self.get(key.parent)
        attempt = frame.attempts.get(key) if frame is not None else None
        if (attempt is None or not attempt.accepted or attempt.driver != driver
                or attempt.wait_ns is not None or wait_begin_ns < attempt.end_ns
                or delta(wait_begin_ns, return_ns) is None):
            self.expired_or_duplicate += 1
            return False
        attempt.wait_ns = (wait_begin_ns, return_ns)
        self.wait_samples.append(return_ns - wait_begin_ns)
        return True

    def observe_display(self, key, driver, ns, source):
        frame = self.get(key.parent)
        attempt = frame.attempts.get(key) if frame is not None else None
        if (attempt is None or not attempt.accepted or attempt.driver != driver or attempt.display is not None
                or delta(attempt.begin_ns, ns) is None or source not in {"platform_present_stage", "display_trace"}):
            return False
        attempt.display = (ns, source)
        return True

    def drain_wait_samples(self):
        samples, self.wait_samples = self.wait_samples, []
        return sum(samples), len(samples)

    def entry_samples(self, keys):
        if any(key.epoch != keys[0].epoch for key in keys):
            raise ValueError("game cadence crosses capture epochs")
        observations = []
        for key in keys:
            frame = self.get(key)
            observations.append((key.frame_id, frame.stamps.get("renderer_present_enter") if frame else None))
        return cadence_samples(observations)


class FrameRecordTests(unittest.TestCase):
    def test_steady_frames_and_hitch_project_from_the_same_game_entry(self):
        collector = Collector()
        keys = [FrameKey(1, frame_id) for frame_id in range(1, 5)]
        entries = [1_000_000, 17_666_667, 34_333_334, 74_333_334]
        for key, entry in zip(keys, entries):
            collector.open(key)
            collector.stamp(key, "renderer_present_enter", entry)
            collector.stamp(key, "replay_present_begin", entry + 2_000_000)
        base = collector.entry_samples(keys)
        self.assertEqual(base, [16_666_667, 16_666_667, 40_000_000])
        self.assertEqual((len(base), sum(base), max(base)), (3, 73_333_334, 40_000_000))
        for key in keys:
            stamps = collector.get(key).stamps
            self.assertEqual(delta(stamps["renderer_present_enter"],
                                   stamps["replay_present_begin"]), 2_000_000)

    def test_frame_can_return_before_replay_and_submit_can_be_missing(self):
        collector = Collector()
        key = FrameKey(1, 1)
        collector.open(key)
        # Grouped by producer arrival, with source timestamps in a different order.
        for name, ns in (("replay_present_begin", 28), ("renderer_present_enter", 20),
                         ("host_present_return", 23), ("simulation_begin", 10),
                         ("outputs_ready_for_handoff", 30)):
            self.assertTrue(collector.stamp(key, name, ns))
        stamps = collector.get(key).stamps
        self.assertEqual(delta(stamps["simulation_begin"], stamps["renderer_present_enter"]), 10)
        self.assertEqual(delta(stamps["host_present_return"], stamps["replay_present_begin"]), 5)
        self.assertIsNone(delta(stamps.get("submit_handoff"), stamps["replay_present_begin"]))
        self.assertFalse(collector.stamp(key, "renderer_present_enter", 99))
        self.assertEqual(stamps["renderer_present_enter"], 20)

    def test_last_submit_requires_a_complete_association_in_admission_order(self):
        collector = Collector()
        key, other = FrameKey(1, 1), FrameKey(1, 2)
        collector.open(key)
        collector.open(other)
        self.assertTrue(collector.submit_handoff(key, 3, 30))
        self.assertTrue(collector.submit_handoff(other, 2, 25))
        self.assertIsNone(collector.last_submit(key, None))
        self.assertIsNone(collector.last_submit(key, (1, 3)))
        self.assertTrue(collector.submit_handoff(key, 1, 20))
        self.assertFalse(collector.submit_handoff(key, 3, 40))
        self.assertEqual(collector.last_submit(key, (1, 3)), 30)
        self.assertEqual(collector.last_submit(other, (2,)), 25)

    def test_generated_outputs_keep_their_parent_and_pruning_keeps_ordinals(self):
        collector = Collector()
        parent = FrameKey(1, 4)
        next_game = FrameKey(1, 5)
        collector.open(parent)
        collector.open(next_game)
        collector.stamp(parent, "renderer_present_enter", 100)
        collector.stamp(next_game, "renderer_present_enter", 140)
        for ordinal, ns in ((1, 110), (2, 120), (3, 130), (0, 140)):
            self.assertTrue(collector.queue_result(AttemptKey(parent, ordinal, 0), Attempt(ns, ns + 1, True)))
        frame = collector.get(parent)
        self.assertEqual(list(frame.attempts), [AttemptKey(parent, i, 0) for i in (1, 2, 3, 0)])
        self.assertEqual(cadence_samples([(i, a.end_ns) for i, a in enumerate(frame.attempts.values())]),
                         [10, 10, 10])
        self.assertEqual(collector.entry_samples([parent, next_game]), [40])
        self.assertTrue(collector.omit(next_game, 1, "fifo_suppressed"))
        self.assertTrue(collector.queue_result(AttemptKey(next_game, 2, 0), Attempt(150, 151, True)))
        self.assertEqual(collector.get(next_game).omitted, {1: "fifo_suppressed"})

    def test_failed_attempt_then_retry_has_one_accepted_output(self):
        collector = Collector()
        parent = FrameKey(1, 2)
        collector.open(parent)
        failed = AttemptKey(parent, 0, 0)
        retry = AttemptKey(parent, 0, 1)
        self.assertTrue(collector.queue_result(failed, Attempt(100, 102, False)))
        self.assertTrue(collector.queue_result(retry, Attempt(103, 104, True, DriverPresent(2, 1))))
        self.assertFalse(collector.queue_result(AttemptKey(parent, 0, 2), Attempt(105, 106, True)))
        self.assertFalse(collector.wait_returned(failed, DriverPresent(1, 1), 102, 103))
        self.assertEqual(sum(a.accepted for a in collector.get(parent).attempts.values()), 1)

    def test_wait_confirmation_is_keyed_and_sum_count_drain_together(self):
        collector = Collector()
        parent = FrameKey(1, 7)
        collector.open(parent)
        a, b = AttemptKey(parent, 1, 0), AttemptKey(parent, 0, 0)
        first, second = DriverPresent(3, 10), DriverPresent(3, 11)
        self.assertTrue(collector.queue_result(a, Attempt(100, 102, True, first)))
        self.assertTrue(collector.queue_result(b, Attempt(110, 112, True, second)))
        self.assertTrue(collector.wait_returned(b, second, 113, 120))
        self.assertEqual(collector.drain_wait_samples(), (7, 1))
        self.assertTrue(collector.wait_returned(a, first, 104, 108))
        self.assertFalse(collector.wait_returned(a, first, 104, 108))
        self.assertEqual(collector.drain_wait_samples(), (4, 1))
        self.assertEqual(collector.drain_wait_samples(), (0, 0))
        output = collector.get(parent).attempts[a]
        self.assertEqual(delta(output.end_ns, output.wait_ns[1]), 6)
        self.assertIsNone(output.display)
        self.assertFalse(collector.observe_display(a, first, 108, "present_wait"))
        self.assertTrue(collector.observe_display(a, first, 106, "platform_present_stage"))
        self.assertEqual(output.display, (106, "platform_present_stage"))

    def test_ring_epoch_and_swapchain_generation_guard_late_feedback(self):
        collector = Collector(capacity=1)
        old = FrameKey(1, 1)
        current = FrameKey(2, 1)
        collector.open(old)
        old_attempt = AttemptKey(old, 0, 0)
        old_present = DriverPresent(8, 1)
        self.assertTrue(collector.queue_result(old_attempt, Attempt(1, 2, True, old_present)))
        collector.open(current)
        new_attempt = AttemptKey(current, 0, 0)
        new_present = DriverPresent(9, 1)
        self.assertTrue(collector.queue_result(new_attempt, Attempt(3, 4, True, new_present)))
        self.assertFalse(collector.wait_returned(old_attempt, old_present, 4, 5))
        self.assertFalse(collector.wait_returned(new_attempt, old_present, 4, 5))
        self.assertIsNone(collector.get(current).attempts[new_attempt].wait_ns)
        self.assertTrue(collector.wait_returned(new_attempt, new_present, 4, 6))
        self.assertEqual(collector.drain_wait_samples(), (2, 1))
        self.assertEqual(collector.expired_or_duplicate, 2)
        with self.assertRaises(ValueError):
            collector.entry_samples([old, current])

    def test_unknown_display_and_overflow_break_cadence(self):
        # Optional display-phase observations in one stream. Sequence 5 was lost.
        trace = [(1, 100), (2, None), (3, 120), (4, 124), (6, 132), (7, 132), (8, 131), (9, 135)]
        self.assertEqual(cadence_samples(trace), [4, 4])
        self.assertIsNone(delta(None, 100))
        self.assertIsNone(delta(100, 99))
        self.assertEqual(delta(100, 100), 0)

    def test_headless_copy_is_available_without_queue_or_display(self):
        collector = Collector()
        key = FrameKey(1, 1)
        collector.open(key)
        collector.stamp(key, "offscreen_copy_submitted", 100)
        frame = collector.get(key)
        self.assertEqual(frame.stamps, {"offscreen_copy_submitted": 100})
        self.assertEqual(frame.attempts, {})
        self.assertEqual(collector.drain_wait_samples(), (0, 0))


if __name__ == "__main__":
    unittest.main()
