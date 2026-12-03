#!/usr/bin/env python3
"""Decodes every QR code test_qr wrote with OpenCV (two detectors, several scales) and compares with the source text.

OpenCV's classic detector is flaky on some perfectly valid codes, so a case passes when ANY detector/scale reads it
exactly. A decode that returns DIFFERENT text is a hard failure: that would be an encoder bug, not a detector one."""
import sys
import cv2
import numpy as np

lines = open(sys.argv[1]).read().split("\n")
classic = cv2.QRCodeDetector()
aruco = cv2.QRCodeDetectorAruco()
ok = unreadable = wrong = 0
i = 0
while i < len(lines) and lines[i]:
    ecc, hx, size = lines[i].split()
    size = int(size)
    text = bytes.fromhex(hx).decode("latin-1") if hx != "-" else ""
    rows = lines[i + 1:i + 1 + size]
    i += 1 + size
    m = np.array([[0 if c == "1" else 255 for c in r] for r in rows], dtype=np.uint8)
    got_exact, got_other = False, None
    for scale in (8, 5, 4, 6, 10):
        img = np.pad(np.kron(m, np.ones((scale, scale), dtype=np.uint8)), scale * 4, constant_values=255)
        for det in (aruco, classic):
            d, _, _ = det.detectAndDecode(img)
            if d == text:
                got_exact = True
            elif d:
                got_other = d
        if got_exact:
            break
    if got_exact:
        ok += 1
    elif got_other is not None:
        wrong += 1
        print("WRONG TEXT ecc=%s version=%d len=%d got=%r" % (ecc, (size - 17) // 4, len(text), got_other[:40]))
    else:
        unreadable += 1
        print("UNREADABLE ecc=%s version=%d len=%d" % (ecc, (size - 17) // 4, len(text)))
print("qr_verify: %d decoded exactly, %d unreadable, %d decoded to the wrong text" % (ok, unreadable, wrong))
sys.exit(1 if (wrong or unreadable) else 0)
