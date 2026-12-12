# rmvpe_hz.py <in.wav> <out.f32>  - the voice's pitch heard by RMVPE (user 2026-12-12 07:35: "RMVPE tabiiy ancha"):
# float32 Hz every 10 ms from 0 s, 0 = no voice. maxmatch_job / maxmatch_edit take <name>_hz.f32 next to <name>.wav and
# let it do all of the hearing (pitch and voicing); without it they use their own tracker as before.
# Needs: pip install rmvpe-onnx (MIT; numpy, onnxruntime MIT, librosa ISC, scipy BSD) and the model rmvpe.onnx
# (RVC's weights, MIT; sha256 5370e71a...) next to this file or at MM_RMVPE_MODEL.
import os, sys, wave
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
SHA = "5370e71ac80af8b4b7c793d27efd51fd8bf962de3a7ede0766dac0befa3660fd"


def model_path():
    return os.environ.get("MM_RMVPE_MODEL") or os.path.join(HERE, "rmvpe.onnx")


def read_wav(path):
    """mono float32 and the rate; 16 / 24 / 32-bit PCM (the server writes 24-bit), else via the soundfile-free fallback"""
    with wave.open(path) as w:
        ch, sw, sr, n = w.getnchannels(), w.getsampwidth(), w.getframerate(), w.getnframes()
        raw = w.readframes(n)
    if sw == 2:
        x = np.frombuffer(raw, "<i2").astype(np.float32) / 32768.0
    elif sw == 3:
        b = np.frombuffer(raw, np.uint8).reshape(-1, 3)
        v = (b[:, 0].astype(np.int32) | (b[:, 1].astype(np.int32) << 8) | (b[:, 2].astype(np.int32) << 16))
        v = np.where(v >= 1 << 23, v - (1 << 24), v)
        x = v.astype(np.float32) / float(1 << 23)
    elif sw == 4:
        x = np.frombuffer(raw, "<i4").astype(np.float32) / 2147483648.0
    else:
        raise ValueError("unsupported sample width %d" % sw)
    if ch > 1:
        x = x.reshape(-1, ch).mean(axis=1)
    return x, sr


def main():
    src, dst = sys.argv[1], sys.argv[2]
    mp = model_path()
    if not os.path.isfile(mp):
        print("no model: " + mp, file=sys.stderr)
        return 2
    import rmvpe_onnx
    x, sr = read_wav(src)
    t, f, c, _ = rmvpe_onnx.RMVPE(model_path=mp).predict(x, sr)
    hz = np.where((f > 50) & (c > 0.03), f, 0.0).astype("<f4")      # the package's own voicing threshold
    tmp = dst + ".part"
    hz.tofile(tmp)
    os.replace(tmp, dst)
    return 0


if __name__ == "__main__":
    sys.exit(main())
