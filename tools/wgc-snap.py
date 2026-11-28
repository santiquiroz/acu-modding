import sys
import threading

from windows_capture import WindowsCapture

TIMEOUT_SECONDS = 8


def capture_window(hwnd: int, out_path: str) -> bool:
    saved = threading.Event()
    capture = WindowsCapture(cursor_capture=False, draw_border=False, window_hwnd=hwnd)

    @capture.event
    def on_frame_arrived(frame, control):
        frame.save_as_image(out_path)
        saved.set()
        control.stop()

    @capture.event
    def on_closed():
        saved.set()

    control = capture.start_free_threaded()
    saved.wait(TIMEOUT_SECONDS)
    if not control.is_finished():
        control.stop()
    return saved.is_set()


if __name__ == "__main__":
    ok = capture_window(int(sys.argv[1]), sys.argv[2])
    sys.exit(0 if ok else 1)
