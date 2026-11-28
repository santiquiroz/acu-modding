import sys
import threading
import time

from windows_capture import WindowsCapture


def count_frames(hwnd: int, seconds: float) -> float:
    frames = []
    done = threading.Event()
    capture = WindowsCapture(cursor_capture=False, draw_border=False, window_hwnd=hwnd)

    @capture.event
    def on_frame_arrived(frame, control):
        frames.append(time.perf_counter())
        if frames[-1] - frames[0] >= seconds:
            control.stop()
            done.set()

    @capture.event
    def on_closed():
        done.set()

    control = capture.start_free_threaded()
    done.wait(seconds + 5)
    if not control.is_finished():
        control.stop()
    if len(frames) < 2:
        return 0.0
    return (len(frames) - 1) / (frames[-1] - frames[0])


if __name__ == "__main__":
    print(f"{count_frames(int(sys.argv[1]), float(sys.argv[2])):.1f}")
