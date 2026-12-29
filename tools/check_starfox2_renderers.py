"""Compare deterministic SF2 battle frames and process teardown on Windows."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
BACKENDS = ("AUTO", "VULKAN", "DIRECT3D 12", "DIRECT3D 11")
MODES = ("SOFTWARE", "GPU_ACCURATE", "GPU_FAST", "MODERN")


def check_gpu_trace(log, *, forced=False):
    # A CPU replay before submission never increments gpu-batches. Require
    # the trace itself so a missing switch cannot look like zero readbacks.
    if "sf2-recovery-gpu-trace: count=" not in log:
        raise RuntimeError("Missing SF2 recovery trace")
    for line in log.splitlines():
        if "scene-readback-us " in line or (not forced and "sf2-recovery-us " in line):
            raise RuntimeError(f"Unexpected SF2 renderer recovery: {line}")


def write_config(config, scratch, settings):
    for key, value in settings.items():
        config, count = re.subn(rf"(?m)^{key} .*?$", f"{key} {value}", config)
        if count != 1:
            raise ValueError(f"Expected one {key} in test configuration")
    (scratch / "pregame.cfg").write_text(config, encoding="utf-8")


def check_residency(exe, config, scratch, *, game_over=False, crossing=False, dxr=False):
    """Measure a paced campaign segment with the actual presentation callback."""
    start, frames = (35515, 120) if game_over else (9300, 360)
    name = "Game Over" if game_over else "Plasma tunnel"
    if crossing:
        start, frames, name = 28100, 72, "Shadow crossing"
    settings = dict(PRESENTATION_FPS=60, DISPLAY_MODE=1, RENDER_SCALE=1,
                    ANTI_ALIASING=0, MOTION_BLUR=0, RTX_LIGHTING=0, SMOOTH_POLYS=0,
                    DLSS45_MODE=0, DLSS_MODE=0, FSR1_MODE=0, RAY_TRACING=0,
                    REFLECTIVE_SURFACES=0, RENDERER_BACKEND=2)
    if dxr:
        name += " DXR"
        settings.update(RAY_TRACING=1, RAY_TRACING_QUALITY=2, ANTI_ALIASING=2, RTX_LIGHTING=3)
    write_config(config, scratch, settings)
    env = {k: v for k, v in os.environ.items() if not k.startswith("STARFOX_")}
    env.update(STARFOX_TEST_HIDDEN="1", STARFOX_TEST_DATA_DIRECTORY=str(scratch),
               STARFOX_TEST_OFFSCREEN_PRESENT="1", STARFOX_TEST_NATIVE_ONLY="1",
               STARFOX_TEST_HOST_CARTRIDGE="1", STARFOX_TEST_EXPERIENCE="SF2",
               STARFOX_TEST_RENDERER="GPU" if dxr else "GPU_FAST", STARFOX_TEST_PRESSES="35:4096",
               STARFOX_TEST_SF2_FLIGHT_SLICE=str(start), STARFOX_TEST_FRAMES=str(frames),
               STARFOX_PROFILE_PRESENT="1", STARFOX_TRACE_GPU="1", STARFOX_TRACE_CPU_PRESENT_COST="1",
               STARFOX_TRACE_SF2_RECOVERY="1", SDL_AUDIODRIVER="dummy")
    if dxr:
        # A portable compute shadow also reports resident-gpu.
        env.update(STARFOX_DISABLE_PORTABLE_SHADOWS="1", STARFOX_TRACE_GPU_RAYS="1")
    result = subprocess.run([exe], cwd=ROOT, env=env, capture_output=True, timeout=240,
                            creationflags=subprocess.CREATE_NO_WINDOW)
    log = result.stderr.decode(errors="replace")
    check_gpu_trace(log)
    rows = [list(map(int, row.split()[1:])) for row in log.splitlines() if row.startswith("sf2-us ")]
    present = [list(map(int, row.split()[1:])) for row in log.splitlines() if row.startswith("sf2-present-us ")]
    summary = re.search(r"sf2-host: completed .*", log)
    batches = summary and re.search(r"gpu-batches=(\d+) resident=(\d+) gpu-replays=0 ", summary[0])
    # Final-frame counters miss transient rejections. A shadow projection
    # without surviving source ink remains separately visible in the log.
    if not summary or " other-rejection-frames=0 " not in summary[0]:
        raise RuntimeError(f"{name} draw coverage failed: {summary[0] if summary else log[-600:]}")
    if crossing:
        # Midpoint tests inspect each pose separately. Here require the
        # live pacer to present both source jobs and actual intermediate poses.
        poses = re.search(r"intermediate-poses=(\d+)", summary[0])
        if (not poses or int(poses[1]) < frames//2 or
                not all(any(lo <= row[0] < hi and row[1] for row in rows)
                        for lo, hi in ((28127, 28132), (28132, 28137)))):
            raise RuntimeError(f"Missing paced camera crossing: {summary[0]}")
    # The fade has blank frames without model jobs. Require actual animated
    # draws on both sides of the blank interval and residency of every batch.
    if (result.returncode or len(rows) != frames or not batches or "driver=direct3d12" not in log
            or len(present) != frames or any(a[:2] != b[:2] for a, b in zip(rows, present))
            or "sf2-source-prewarm: completed" not in log
            or (dxr and ("shadows=resident-gpu" not in summary[0] or "ray-scene declined" in log
                         or "ray-scene missing producer" in log))
            or batches[1] != batches[2] or "scene-readback-us" in log or "GPU effects fallback" in log
            or (game_over and (" mode=3 " not in summary[0] or rows[-1][0] < 35620
                               or not any(r[1] and r[0] < 35574 for r in rows)
                               or not any(r[1] and r[0] >= 35600 for r in rows)))
            or (not game_over and (int(batches[2]) != frames or rows[-1][0] < (28137 if crossing else 9600)))):
        raise RuntimeError(f"{name} replay failed, {len(rows)} frames, {log[-600:]}")
    elapsed = [sum(row[3:]) for row in rows]
    times = sorted(elapsed)
    # The final stage includes the frame limiter. Keep the first submission
    # visible separately so its cost cannot mask recurring stalls.
    work = [duration - detail[-2] for duration, detail in zip(elapsed, present)]
    # The worst paced interval can include a long intentional wait even
    # when the real spike is in another frame. Report them separately.
    def breakdown(index):
        stages = rows[index][3:]
        wait = present[index][-2]
        if len(stages) != 6 or wait > stages[-1]:
            raise RuntimeError(f"Invalid presentation timing at frame {index}")
        return (f"frame={index} slice={rows[index][0]} simulation={stages[0]} "
                f"geometry={stages[1]} composition={stages[2]} submission={stages[3]} "
                f"effects={stages[4]} presentation={stages[5]-wait} limiter={wait}")
    slow = max(range(1, frames), key=work.__getitem__)
    print(f"{name} excluding limiter, ms: first={work[0]/1000:.2f} "
          f"p95={sorted(work)[frames*95//100-1]/1000:.2f} "
          f"worst after first={work[slow]/1000:.2f} at slice {rows[slow][0]}, "
          f"over 60 Hz budget={sum(t*60 > 1000000 for t in work)}/{frames}")
    worst = max(range(frames), key=elapsed.__getitem__)
    print(f"Slowest work after startup (us) {breakdown(slow)}")
    print(f"Longest paced interval (us) {breakdown(worst)}")
    poses = [list(map(int, row.split()[1:])) for row in log.splitlines() if row.startswith("sf2-pose-us ")]
    if poses:
        if [p[0] for p in poses] != [r[0] for r in rows] or any(p[2] > p[1] for p in poses):
            raise RuntimeError("Invalid SF2 animation clock trace")
        # Exclude the first interval, which initializes the presentation grid.
        def uneven_steps(column):
            return sum(abs((b[column] - a[column]) * 60 - 1000000) > 60000
                       for a, b in zip(poses[1:], poses[2:]))
        print(f"Steps over 1 ms from 60 Hz cadence out of {len(poses)-2}, "
              f"wall={uneven_steps(1)} animation={uneven_steps(2)}")
    late = [i for i in range(1, frames) if elapsed[i] > 20000]
    print(f"After startup {len(late)} intervals exceeded 20 ms, "
          f"{sum(work[i]*60 <= 1000000 for i in late)} with work inside 60 Hz budget, "
          f"{sum(i+1 < frames and elapsed[i+1] < 13333 for i in late)} followed by <13.33 ms")
    print(f"{name} including pacing, ms: median={times[frames//2-1]/1000:.2f} "
          f"p95={times[frames*95//100-1]/1000:.2f} worst={times[-1]/1000:.2f} "
          f"over20={sum(t > 20000 for t in times)}. {summary[0]}")


def check_motion_recovery(exe, config, scratch):
    """Exercise a paced transition between meshes and span-only draws."""
    settings = dict(PRESENTATION_FPS=60, DISPLAY_MODE=1, RENDER_SCALE=1,
                    ANTI_ALIASING=2, MOTION_BLUR=2, SCENE_ENHANCEMENTS=60,
                    PARTICLE_ENHANCEMENTS=3, DEPTH_ENHANCEMENTS=1,
                    DLSS45_MODE=0, DLSS_MODE=0, FSR1_MODE=0, RAY_TRACING=0,
                    RENDERER_BACKEND=2)
    write_config(config, scratch, settings)
    env = {k: v for k, v in os.environ.items() if not k.startswith("STARFOX_")}
    env.update(STARFOX_TEST_HIDDEN="1", STARFOX_TEST_DATA_DIRECTORY=str(scratch),
               STARFOX_TEST_OFFSCREEN_PRESENT="1", STARFOX_TEST_NATIVE_ONLY="1",
               STARFOX_TEST_HOST_CARTRIDGE="1", STARFOX_TEST_EXPERIENCE="SF2",
               STARFOX_TEST_RENDERER="GPU", STARFOX_TEST_PRESSES="35:4096",
               STARFOX_TEST_SF2_FLIGHT_SLICE="5800", STARFOX_TEST_FRAMES="360",
               STARFOX_TEST_MOTION_BLUR_LIVE="1", STARFOX_TRACE_GPU="1",
               STARFOX_TRACE_SF2_RECOVERY="1", SDL_AUDIODRIVER="dummy")
    result = subprocess.run([exe], cwd=ROOT, env=env, capture_output=True, timeout=240,
                            creationflags=subprocess.CREATE_NO_WINDOW)
    log = result.stderr.decode(errors="replace")
    # Submission counters alone miss readbacks during downstream effects.
    check_gpu_trace(log)
    history = "".join(re.findall(r"motion-blur-live: applied=1 history=([01])", log))
    summary = re.search(r"sf2-host: completed .*", log)
    if (result.returncode or not summary or "resident=360 " not in summary[0]
            or " other-rejection-frames=0 " not in summary[0]
            or "driver=direct3d12" not in log or len(history) != 360
            or "scene-readback-us" in log or "GPU effects fallback" in log):
        raise RuntimeError(f"motion recovery failed, {len(history)} applied frames, {log[-600:]}")
    if not re.search("10+1", history):
        raise RuntimeError("No loss and recovery of history after startup")
    print(f"Motion recovery passed with {history.count('1')} history frames. {summary[0]}")


def check_flash(exe, config, scratch, msaa=False):
    """Keep model batches resident across both intro colour windows."""
    write_config(config, scratch, dict(
        PRESENTATION_FPS=60, DISPLAY_MODE=1, RENDER_SCALE=1, AA_TYPE=6 if msaa else 4,
        ANTI_ALIASING=2, MOTION_BLUR=0, DLSS45_MODE=0, DLSS_MODE=0,
        FSR1_MODE=0, RAY_TRACING=0, RENDERER_BACKEND=2))
    env = {k: v for k, v in os.environ.items() if not k.startswith("STARFOX_")}
    env.update(STARFOX_TEST_HIDDEN="1", STARFOX_TEST_DATA_DIRECTORY=str(scratch),
               STARFOX_TEST_OFFSCREEN_PRESENT="1", STARFOX_TEST_NATIVE_ONLY="1",
               STARFOX_TEST_HOST_CARTRIDGE="1", STARFOX_TEST_EXPERIENCE="SF2",
               STARFOX_TEST_RENDERER="GPU", STARFOX_TEST_PRESSES="35:4096",
               STARFOX_TEST_SF2_FLIGHT_SLICE="946", STARFOX_TEST_FRAMES="112",
               STARFOX_TEST_UNPACED="1", STARFOX_TRACE_GPU="1", STARFOX_TRACE_MSAA="1",
               STARFOX_TRACE_SF2_RECOVERY="1",
               SDL_AUDIODRIVER="dummy")
    result = subprocess.run([exe], cwd=ROOT, env=env, capture_output=True, timeout=240,
                            creationflags=subprocess.CREATE_NO_WINDOW)
    log = result.stderr.decode(errors="replace")
    check_gpu_trace(log)
    mode = "MSAA colour window" if msaa else "TAA"
    resolved = log.count("msaa-colour-window: resolved 400x224" if msaa else "taa: resolved 800x448")
    if (result.returncode or "driver=direct3d12" not in log or "MSAA scene fallback" in log
            or (resolved != 82 if msaa else resolved < 108)
            or not re.search(r"sf2-host: completed slices=1058 .*gpu-batches=112 resident=112 gpu-replays=0 ", log)
            or "scene-readback-us" in log or "GPU effects fallback" in log):
        raise RuntimeError(f"intro flash failed, {resolved} {mode} resolves, {log[-600:]}")
    print(f"Intro flash passed with {resolved} {mode} resolves and 112 resident batches.")


def run(exe, config, scratch, mode, backend, start, frames, *, scale=1, sequence=None,
        dxr=False, plain=False, forced_recovery=False):
    settings = dict(PRESENTATION_FPS=60, DISPLAY_MODE=1, RENDER_SCALE=scale-1,
                    ANTI_ALIASING=0, TWO_D_FILTER=0, BLOOM=0, SHOW_FPS=0,
                    DLSS45_MODE=0, DLSS_MODE=0, FSR1_MODE=0, RAY_TRACING=0,
                    RENDERER_BACKEND=backend)
    if scale == 2 or sequence:
        settings.update(SCENE_ENHANCEMENTS=0, PARTICLE_ENHANCEMENTS=0,
                        DEPTH_ENHANCEMENTS=0, MOTION_BLUR=0)
    if plain:
        # Compare the source frame without backend-specific enhancement passes.
        settings.update(ENHANCED_GRAPHICS=0, SMOOTH_POLYS=0, RTX_LIGHTING=0,
                        EFFECTS=0, MANIPULATION=0, MATERIAL=0, WORLD_EFFECTS=0,
                        WORLD_DISTORTION=0, MODEL_SPECIAL_FX=0, WORLD_SPECIAL_FX=0,
                        GLOBAL_ENHANCEMENTS=0, PHOSPHOR_PERSISTENCE=0,
                        ADAPTIVE_EXPOSURE=0, WATER_CAUSTICS=0, SHADOW_SOFTNESS=0,
                        CAMERA_RESPONSE=0, VOLUMETRIC_FOG=0, BLOOM_2D=0,
                        MODEL_SMOOTHING=0, ASTEROID_MODELS=0, CHROMATIC_ABERRATION=0,
                        HDR_EFFECT=0, SOFTWARE_SHADOWS=0, REFLECTIVE_SURFACES=0,
                        AA_TYPE=0, STEREO_OUTPUT=0, LEIA_SR=0, HIPOLY_ARWINGS=0,
                        DYNAMIC_LIGHTING=0, PROJECTILE_MODELS=0, EXPLOSION_MODELS=0)
        settings.update({f"ENVIRONMENT_{i}": 0 for i in range(6)})
    if dxr:
        settings.update(RAY_TRACING=1, REFLECTIVE_SURFACES=1, AA_TYPE=0)
    write_config(config, scratch, settings)
    image = scratch / f"{mode}-{backend}.bmp"
    gpu = mode != "SOFTWARE" and backend != 3
    env = {k: v for k, v in os.environ.items() if not k.startswith("STARFOX_")}
    env.update(STARFOX_TEST_HIDDEN="1", STARFOX_TEST_DATA_DIRECTORY=str(scratch),
               STARFOX_TEST_OFFSCREEN_PRESENT=str(int(gpu)), STARFOX_TEST_NATIVE_ONLY="1",
               STARFOX_TEST_HOST_CARTRIDGE="1", STARFOX_TEST_EXPERIENCE="SF2",
               STARFOX_TEST_RENDERER=mode, STARFOX_TEST_PRESSES="35:4096",
               STARFOX_TEST_SF2_FLIGHT_SLICE=str(start), STARFOX_TEST_UNPACED="1",
               STARFOX_TEST_FRAMES=str(frames), STARFOX_CAPTURE_PRESENTATION_PATH=str(image),
               SDL_AUDIODRIVER="dummy")
    if dxr:
        env.update(STARFOX_TRACE_GPU="1", STARFOX_TRACE_GPU_RAYS="1")
    if gpu:
        env.update(STARFOX_TRACE_SF2_RECOVERY="1")
    if forced_recovery:
        env.update(STARFOX_TEST_FAIL_SF2_SUBMISSION="1")
    if sequence:
        first, last, interval = sequence
        env.update(STARFOX_CAPTURE_PRESENTATION_SEQUENCE="1",
                   STARFOX_CAPTURE_PRESENTATION_FIRST=str(first),
                   STARFOX_CAPTURE_PRESENTATION_LAST=str(last),
                   STARFOX_CAPTURE_PRESENTATION_INTERVAL=str(interval))
    result = subprocess.run([exe], cwd=ROOT, env=env, capture_output=True, timeout=240,
                            creationflags=subprocess.CREATE_NO_WINDOW)
    log = result.stderr.decode(errors="replace")
    if result.returncode:
        raise RuntimeError(f"exit {result.returncode:#x} after {log[-350:]}")
    if gpu:
        check_gpu_trace(log, forced=forced_recovery)
    picker = re.findall(r"renderer-picker: (.*)", log)
    summaries = re.findall(r"sf2-host: completed (.*)", log)
    if not picker or not summaries or not image.is_file():
        raise RuntimeError(f"missing renderer, completion or capture: {log[-350:]}")
    picked = picker[-1].strip()
    expected = ("actual=software" if mode == "SOFTWARE" else
                ("actual=gpu", "driver=vulkan", "driver=direct3d12", "actual=direct3d11")[backend])
    if expected not in picked or f"requested={BACKENDS[backend]} " not in picked:
        raise RuntimeError(f"unexpected renderer {picked}")
    stats = dict(re.findall(r"([\w-]+)=(\S+)", summaries[-1]))
    if forced_recovery:
        recoveries = re.findall(r"sf2-recovery-us source-slice=(\d+) reason=(\S+)", log)
        if (not recoveries or any(reason != "gpu-submission" for _, reason in recoveries)
                or "scene-readback-us" in log):
            raise RuntimeError(f"forced GPU submission recovery missing or read back the scene: {log[-600:]}")
    if dxr and (any(stats.get(key) != "resident-gpu" for key in ("shadows", "reflections"))
                or "scene-readback-us" in log or "ray-scene missing producer" in log):
        raise RuntimeError(f"Incomplete resident DXR pass: {summaries[-1]}")
    if (int(stats["slices"]) != start + frames or int(stats["gpu-replays"]) or
            stats["canvas"] != "400x224" or int(stats["scale"]) != scale or
            int(stats["resident"]) != int(stats["gpu-batches"]) or
            bool(int(stats["resident"])) != (gpu and not forced_recovery)):
        raise RuntimeError(summaries[-1])
    from PIL import Image
    with Image.open(image) as source:
        rgb = source.convert("RGB")
    if rgb.size != (400*scale, 224*scale) or rgb.getcolors(7) is not None:
        raise RuntimeError("empty or unexpected battle frame")
    print(f"{mode}: {picked}, resident={stats['resident']}, exit=0", flush=True)
    return rgb.tobytes()


def check_forced_recovery(exe, config, scratch, start, frames):
    """Recover the same 2x source frame without reading GPU model pixels."""
    from PIL import Image, ImageChops
    reference = None
    for mode in ("SOFTWARE", "GPU_ACCURATE", "GPU_FAST"):
        with tempfile.TemporaryDirectory(dir=scratch) as folder:
            data = run(exe, config, Path(folder), mode, 2, start, frames, scale=2, plain=True,
                       forced_recovery=mode != "SOFTWARE")
        # SDL and GPU presentation can round 2x samples differently. Compare the
        # complete logical frame, retaining a tight two-level channel tolerance.
        frame = Image.frombytes("RGB", (800, 448), data).resize((400, 224), Image.Resampling.BOX)
        if reference is None:
            reference = frame
        else:
            error = max(hi for _, hi in ImageChops.difference(reference, frame).getextrema())
            if error > 2:
                raise RuntimeError(f"{mode} forced recovery differs from software by {error} channel levels")
    print("Forced D3D12 recovery matched software at 2x with no scene readback.")


def check_pigma_blast(exe, config, scratch):
    """Follow the red window as its centre moves through the left margin."""
    from PIL import Image
    for mode in ("SOFTWARE", "GPU_ACCURATE"):
        run(exe, config, scratch, mode, 2, 13950, 49, sequence=(40, 46, 3))
        # The green starfield has no underlying red at these positions.
        # The blast crosses the old x=69 boundary, fades, then exits left.
        previous = 256
        for frame, inside, outside in (
                (40, (69, 90, 120), (40, 140)),
                (43, (40, 69, 100), (5, 140)),
                (46, (5, 40, 69, 100), (120, 140)),
                (49, (5, 40, 69, 80), (100, 140))):
            suffix = f".frame-{frame}.bmp" if frame != 49 else ""
            path = scratch / f"{mode}-2.bmp{suffix}"
            with Image.open(path) as source:
                red = source.convert("RGB").getchannel("R")
            path.unlink()
            levels = [red.getpixel((x, 30)) for x in inside]
            if (not 0 < max(levels) < previous or max(levels)-min(levels) > 2 or
                    any(red.getpixel((x, 30)) > 2 for x in outside)):
                raise RuntimeError(f"{mode} Pigma blast clipped or banded at frame {frame}: {levels}")
            previous = max(levels)
    print("Pigma left-edge blast and fade passed on software and D3D12")


def check_titania_panels(exe, config, scratch, dxr=False):
    # Frame 2889 shows two oblique side panels and a narrow roof texture.
    # A fractional SDL crop shifted one side by a pixel on software.
    regions = ((236, 196, 282, 290), (520, 196, 564, 290), (372, 115, 425, 124))
    from PIL import Image
    reference = None
    for mode in (("GPU_ACCURATE",) if dxr else ("SOFTWARE", "GPU_ACCURATE")):
        data = run(exe, config, scratch, mode, 2, 17479, 40, scale=2, dxr=dxr)
        frame = Image.frombytes("RGB", (800, 448), data)
        panels = [frame.crop(box) for box in regions]
        if any(panel.getcolors(1) is not None for panel in panels):
            raise RuntimeError(f"{mode} missing Titania panel detail")
        if reference is not None:
            for box, a, b in zip(regions, reference, panels):
                if a.tobytes() != b.tobytes():
                    raise RuntimeError(f"Titania texture alignment differs at {box}")
        reference = panels
    if dxr:
        # Both panels were fully lit when textured casters were missing.
        # Replaying cut meshes via the separate DXR path blacked out both.
        left, right = (p.convert("L").resize((1, 1)).getpixel((0, 0)) for p in panels[:2])
        if not (left > 100 and 10 < right < left - 40):
            raise RuntimeError(f"Titania DXR panel light levels: {left}, {right}")
        print(f"Titania resident DXR panel light levels: {left}, {right}")
    else:
        print("Titania side panels and roof matched at 2x")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path)
    parser.add_argument("config", type=Path, help="read-only reference pregame.cfg")
    parser.add_argument("--slice", type=int, default=10680)
    parser.add_argument("--frames", type=int, default=64)
    parser.add_argument("--titania-panels", action="store_true",
                        help="compare 2x software and D3D12 texture placement at slice 17519")
    parser.add_argument("--titania-dxr", action="store_true",
                        help="require resident DXR and check Titania panel lighting")
    parser.add_argument("--pigma-blast", action="store_true",
                        help="check the left-edge explosion in battle 3")
    parser.add_argument("--motion-recovery", action="store_true",
                        help="run the paced D3D12 motion recovery test alone")
    parser.add_argument("--plasma-pace", action="store_true",
                        help="measure the first campaign tunnel at 60 FPS on GPU Fast")
    parser.add_argument("--game-over-pace", action="store_true",
                        help="check GPU residency across the Game Over transition")
    parser.add_argument("--shadow-pace", action="store_true",
                        help="check live interpolation as a visible shadow crosses the camera")
    parser.add_argument("--pace-dxr", action="store_true",
                        help="enable ray tracing and enhanced lighting in the pace checks")
    parser.add_argument("--temporal-flash", action="store_true",
                        help="check D3D12 TAA residency through the intro flash")
    parser.add_argument("--msaa-flash", action="store_true",
                        help="check D3D12 per-sample flash blending with 4x MSAA")
    parser.add_argument("--forced-recovery", action="store_true",
                        help="force D3D12 submission failures and compare recovery with software")
    parser.add_argument("--modes", choices=MODES, nargs="+", default=MODES)
    parser.add_argument("--backends", type=int, choices=range(4), nargs="+", default=range(4))
    args = parser.parse_args()
    if args.pace_dxr and not (args.plasma_pace or args.game_over_pace or args.shadow_pace):
        parser.error("--pace-dxr needs --plasma-pace, --shadow-pace or --game-over-pace")
    if os.name != "nt" or args.frames <= 35 or args.slice < 0:
        parser.error("requires Windows, a nonnegative battle slice and more than 35 frames")
    config = args.config.read_text(encoding="utf-8-sig")
    if (args.plasma_pace or args.shadow_pace or args.motion_recovery or args.temporal_flash or args.msaa_flash or args.titania_panels
            or args.titania_dxr or args.pigma_blast or args.forced_recovery or args.game_over_pace):
        with tempfile.TemporaryDirectory(dir=ROOT / "build/validation/active") as tmp:
            if args.plasma_pace:
                check_residency(args.exe.resolve(), config, Path(tmp), dxr=args.pace_dxr)
            if args.shadow_pace:
                check_residency(args.exe.resolve(), config, Path(tmp), crossing=True, dxr=args.pace_dxr)
            if args.game_over_pace:
                check_residency(args.exe.resolve(), config, Path(tmp), game_over=True, dxr=args.pace_dxr)
            if args.forced_recovery:
                check_forced_recovery(args.exe.resolve(), config, Path(tmp), args.slice, args.frames)
            if args.pigma_blast:
                check_pigma_blast(args.exe.resolve(), config, Path(tmp))
            if args.titania_panels:
                check_titania_panels(args.exe.resolve(), config, Path(tmp))
            if args.titania_dxr:
                check_titania_panels(args.exe.resolve(), config, Path(tmp), dxr=True)
            if args.motion_recovery:
                check_motion_recovery(args.exe.resolve(), config, Path(tmp))
            if args.temporal_flash:
                check_flash(args.exe.resolve(), config, Path(tmp))
            if args.msaa_flash:
                check_flash(args.exe.resolve(), config, Path(tmp), msaa=True)
        return
    failures = []
    references = {}
    for mode in args.modes:
        # Software uses SDL's software renderer regardless of GPU preference.
        for backend in ([2] if mode == "SOFTWARE" else args.backends):
            try:
                with tempfile.TemporaryDirectory(dir=ROOT / "build/validation/active") as tmp:
                    pixels = run(args.exe.resolve(), config, Path(tmp), mode, backend,
                                 args.slice, args.frames)
                group = "software" if mode == "SOFTWARE" else "d3d11" if backend == 3 else "gpu"
                if pixels != references.setdefault(group, pixels):
                    raise RuntimeError(f"frame mismatch within {group}")
            except (OSError, RuntimeError, subprocess.TimeoutExpired) as exc:
                failures.append(f"{mode} {BACKENDS[backend]}: {exc}")
    if failures:
        raise SystemExit("\n".join(failures))


if __name__ == "__main__":
    main()
