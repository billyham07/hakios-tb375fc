#!/usr/bin/env python3
"""Replay real home-screen gestures over device SSH and summarize USB frame timings.

Build with tbfb_timeline=1. Run on wo4 while devloop --resident is active:
  python3 bin/tb375fc-gpu-frames.py --log work/logs/devloop/<round>/usb-stream.log \
      --out work/evidence/<new-directory>
Use --analyze-only to re-read a captured log without touching the device.
The measured window includes the sysctl/gesture command handoff, not just steady-state animation.
"""
import argparse
import json
import re
import subprocess
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FRAME = re.compile(r'tb375fc-frame: shown (\d+) ready (\d+) shown (\d+) done (\d+)')
PIPELINE = re.compile(r'tb375fc-frame: pipeline (\d+) arrived (\d+) queued (\d+) picked (\d+) gpu (\d+) ready (\d+) shown (\d+) done (\d+)')
PACING = re.compile(r'tb375fc-frame: pipeline \d+ .* done (\d+) pace (\d+) scan (\d+) direct (\d+)')
MARK = re.compile(r'tb375fc-frame: mark (\d+) at (\d+) frames (\d+)')
CLOCK_SYNC = re.compile(r'\[\s*(\d+(?:\.\d+)?)\]:.*metal16 backboardd: tl sync (\d+)')
CB_LINE = re.compile(r'metal16 backboardd: tl (\d+ .*)')
CB = re.compile(r'(\d+) (\d+) (-?\d+) (\d+) (\d+) (\d+)\.(\d+)\.(\d+) (\d+)\.(\d+)\.(-?\d+)\.(-?\d+)\.(-?\d+)(?:@\d+)?')
TOUCH = re.compile(r'\[\s*(\d+(?:\.\d+)?)\]:.*tb375fc-touch: bridge type=')


def timing_stats(values):
    values = sorted(values)
    if not values:
        return None
    return dict(mean=round(sum(values) / len(values), 3),
                p50=round(values[len(values) // 2], 3),
                p95=round(values[int((len(values) - 1) * .95)], 3),
                max=round(values[-1], 3))


def summarize(log, gestures):
    frames, marks, touches, pipeline, legacy, pacing = [], {}, [], [], [], {}
    buffers, clock_offsets = [], []
    for line in log.splitlines():
        if match := FRAME.search(line):
            frames.append(int(match[4]))
            legacy.append(tuple(map(int, match.groups()[1:])))
        if match := PIPELINE.search(line):
            pipeline.append(tuple(map(int, match.groups()[1:])))
        if match := PACING.search(line):
            pacing[int(match[1])] = tuple(map(int, match.groups()[1:]))
        if match := MARK.search(line):
            marks[int(match[1])] = int(match[2])
        if match := CLOCK_SYNC.search(line):
            clock_offsets.append(round(float(match[1]) * 1e6) - int(match[2]))
        if match := CB_LINE.search(line):
            for item in match[1].split(';'):
                if cb := CB.fullmatch(item):
                    buffers.append(tuple(map(int, cb.groups())))
        if match := TOUCH.search(line):
            touches.append(round(float(match[1]) * 1e6))
    rows, intervals_all, windows = [], [], []
    for index in range(gestures):
        first, last = 1000 + 2 * index, 1001 + 2 * index
        if first not in marks or last not in marks:
            continue
        start, end = marks[first], marks[last]
        windows.append((start, end))
        shown = sorted(t for t in frames if start <= t < end)
        intervals = sorted((b - a) / 1000 for a, b in zip(shown, shown[1:]))
        intervals_all.extend(intervals)
        def percentile(p):
            return round(intervals[min(len(intervals) - 1, int((len(intervals) - 1) * p))], 3) if intervals else None
        rows.append(dict(gesture=index, direction='left' if index % 2 == 0 else 'right',
                         window_ms=round((end - start) / 1000, 3), frames=len(shown),
                         window_fps=round(len(shown) * 1e6 / (end - start), 2) if end > start else None,
                         interval_p50_ms=percentile(.5), interval_p95_ms=percentile(.95),
                         intervals_over_25ms=sum(t > 25 for t in intervals),
                         physical_touch_events=sum(start <= t < end for t in touches)))
    def selected(t):
        return any(a <= t < b for a, b in windows)
    # A sync line's kernel timestamp follows the uptime read by an IPC. The
    # minimum observed delta estimates clock offset without IPC queue latency.
    clock_offset = min(clock_offsets) if clock_offsets else 0
    commands = [t for t in buffers if selected(t[0] * 100 + clock_offset)]
    measured = [t for t in commands if t[2] >= 0 and t[3] > 0]
    cb_names = {'encode_to_commit_ms': 1, 'gpu_start_delay_ms': 2,
                'gpu_execution_ms': 3, 'commit_to_callback_ms': 4,
                'replay_delay_ms': 8, 'runtime_submit_ms': 9, 'scheduled_ms': 10}
    cb_phases = {name: timing_stats([t[i] / 10 for t in (measured if i in (2, 3) else commands) if t[i] >= 0])
                 for name, i in cb_names.items()}
    cb_phases['callback_after_gpu_ms'] = timing_stats([max(0, t[4] - t[2] - t[3]) / 10 for t in measured])
    groups = {}
    for t in measured:
        groups.setdefault(t[5:8], []).append(t[3] / 10)
    workloads = [dict(passes=k[0], draws=k[1], kpx=k[2], count=len(v),
                      gpu_ms=timing_stats(v), total_gpu_ms=round(sum(v), 3)) for k, v in groups.items()]
    traces = [t for t in pipeline if selected(t[-1])]
    old = [t for t in legacy if selected(t[-1])]
    names = ['swap_hook_ms', 'presenter_queue_ms', 'mali_fence_ms',
             'surface_wait_ms', 'software_pace_ms', 'scanout_ms']
    phases = {name: timing_stats([(t[i + 1] - t[i]) / 1000 for t in traces])
              for i, name in enumerate(names)}
    phases['swap_to_scanout_ms'] = timing_stats([(t[-1] - t[0]) / 1000 for t in traces])
    paced = [pacing[t[-1]] for t in traces if t[-1] in pacing]
    if paced:
        phases['software_pace_ms'] = timing_stats([t[0] / 1000 for t in paced])
        phases['scanout_ms'] = timing_stats([t[1] / 1000 for t in paced])
    return dict(gestures=rows, complete=len(rows) == gestures,
                physical_input_overlap=any(row['physical_touch_events'] for row in rows),
                total_frames=sum(row['frames'] for row in rows),
                window_fps=round(sum(row['frames'] for row in rows) * 1000 /
                                 sum(row['window_ms'] for row in rows), 2) if rows else None,
                active_interval_fps=round(len(intervals_all) * 1000 / sum(intervals_all), 2) if intervals_all else None,
                interval_ms=timing_stats(intervals_all),
                display_pace_ms=timing_stats([(t[1] - t[0]) / 1000 for t in old]),
                display_scanout_ms=timing_stats([(t[2] - t[1]) / 1000 for t in old]),
                pipeline=dict(frames=len(traces), hardware_paced_frames=sum(t[2] for t in paced), phases=phases),
                command_buffers=dict(count=len(commands), gpu_measured=len(measured),
                                     clock_offset_us=clock_offset, clock_sync_samples=len(clock_offsets),
                                     clock_inconsistent=sum(t[2] + t[3] > t[4] + 2 for t in measured),
                                     phases=cb_phases,
                                     workloads=sorted(workloads, key=lambda r: -r['total_gpu_ms'])[:8]))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--log', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--gestures', type=int, default=8)
    parser.add_argument('--analyze-only', action='store_true')
    args = parser.parse_args()
    if not 1 <= args.gestures <= 50:
        parser.error('--gestures must be 1..50')
    args.out.mkdir(parents=True, exist_ok=False)
    if not args.analyze_only:
        commands = ['/redwood/bin/rwtouch button home wait 3']
        for index in range(args.gestures):
            x0, x1 = (.85, .15) if index % 2 == 0 else (.15, .85)
            commands += [f'sysctl -w kern.hakios.tb_fb_mark={1000 + 2 * index}',
                         f'/redwood/bin/rwtouch swipe {x0} 0.5 {x1} 0.5 800',
                         f'sysctl -w kern.hakios.tb_fb_mark={1001 + 2 * index}',
                         '/redwood/bin/rwtouch wait 2']
        command = 'set -e; export PATH=/var/jb/usr/sbin:/var/jb/sbin:/var/jb/usr/bin:/var/jb/bin:$PATH; ' + '; '.join(commands)
        with (args.out / 'replay.log').open('w') as output:
            subprocess.run([str(ROOT / 'bin/tb375fc-ssh'), command], cwd=ROOT,
                           stdout=output, stderr=subprocess.STDOUT, check=True,
                           timeout=60 + args.gestures * 6)
        time.sleep(2)  # USB log capture flush, not an estimate of device completion
    result = summarize(args.log.read_text(errors='replace'), args.gestures)
    (args.out / 'summary.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result, indent=2))
    return 0 if result['complete'] and result['total_frames'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
