"""Optional synchronized game-only clips. No desktop capture, microphone or system audio."""
import re
from pathlib import Path
from compare import png_ok

STEP = 125
ROLES = ("host", "client")


def preflight():
    try:
        import cv2
        import numpy
    except ImportError as exc:
        raise RuntimeError("Recording requires opencv-python-headless and NumPy") from exc
    cv2.setNumThreads(1)


def encode(target, feeds, slots):
    """Each frame occupies its own clock slot. Never fill a gap by replaying a stale image."""
    import cv2
    import numpy as np
    if target.exists():
        raise ValueError("Video already exists")
    temp = target.with_suffix(".partial.mp4")
    if temp.exists():
        raise ValueError("Previous partial clip retained")
    writer = cv2.VideoWriter(str(temp), cv2.VideoWriter_fourcc(*"mp4v"), 1000/STEP, (1600,480))
    try:
        if not writer.isOpened():
            raise RuntimeError("MP4 encoder unavailable")
        canvas = np.zeros((480,1600,3),dtype=np.uint8)
        for i in range(slots):
            canvas.fill(0)
            for role, left in zip(ROLES, (0,800)):
                label = f"{role.title()}    {i*STEP/1000:.3f} s    No frame"
                if i in feeds[role]:
                    t, file = feeds[role][i]
                    image = cv2.imdecode(np.fromfile(file,dtype=np.uint8),cv2.IMREAD_COLOR)
                    if image is None or image.size == 0:
                        raise RuntimeError("Unreadable game frame")
                    canvas[:450,left:left+800] = cv2.resize(image,(800,450))
                    label = f"{role.title()}    {t/1000:.3f} s"
                cv2.putText(canvas,label,(left+15,471),cv2.FONT_HERSHEY_SIMPLEX,.55,(230,230,230),1,cv2.LINE_AA)
            writer.write(canvas)
    finally:
        writer.release()
    cap = cv2.VideoCapture(str(temp))
    try:
        if not cap.isOpened() or any(not cap.read()[0] for _ in range(slots)) or cap.read()[0]:
            raise RuntimeError("MP4 decode check failed")
    finally:
        cap.release()
    temp.rename(target)


def collect(directory, duration_ms, record):
    """Run after the game copies close. Preserve raw frames if encoding fails."""
    root = Path(directory).resolve()
    if not 0 < duration_ms <= 180000:
        raise ValueError("Invalid capture duration")
    slots = (duration_ms + STEP-1)//STEP
    result = dict(saved=False, fps=1000//STEP, slots=slots, audio=False)
    feeds = {}
    generated = []
    for role in ROLES:
        folder = root / role / "frames"
        if folder.resolve() != folder:
            raise ValueError("Unexpected capture path")
        feed = feeds[role] = {}
        for f in sorted(folder.glob("v_*.png")):
            if not re.fullmatch(r"v_[0-9]{6}\.png",f.name) or f.is_symlink() or not f.is_file():
                continue
            t = int(f.stem[2:])
            if t >= duration_ms:
                continue
            generated.append(f)
            if t//STEP not in feed and png_ok(f):
                feed[t//STEP] = (t,f)
        times = [t for t, _ in feed.values()]
        result[role] = dict(frames=len(times), missed=slots-len(times),
                            max_gap_ms=max((b-a for a,b in zip([0]+times,times+[duration_ms]))))
    if record:
        if not all(feeds.values()):
            result["error"] = "No paired frames"
            return result
        try:
            encode(root/"fight.mp4",feeds,slots)
        except Exception as exc:
            result["error"] = str(exc)
            return result
        result["saved"] = True
    for f in generated:
        f.unlink()
    return result
