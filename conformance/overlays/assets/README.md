# The Night Post

The story in [publication.py](../publication.py) and the [harbor illustration](harbor.svg)
were created for the ReaderCore Media Overlays example. The checked-in
[MP3](post.mp3) is synthetic English narration of that story. The EPUB build
reads it directly and needs only Python's standard library.

## Audio provenance

The recording was generated offline on macOS arm64 using the `slt` voice
bundled with [CMU Flite 2.2](https://github.com/festvox/flite/tree/e9e2e37c329dbe98bfeb27a1828ef9a71fa84f88).
The synthesizer was built with `./configure --disable-shared --with-audio=none`
and `make`. See the [CMU US SLT voice source](https://github.com/festvox/flite/blob/e9e2e37c329dbe98bfeb27a1828ef9a71fa84f88/lang/cmu_us_slt/cmu_us_slt.c)
and [Flite license](https://github.com/festvox/flite/blob/e9e2e37c329dbe98bfeb27a1828ef9a71fa84f88/COPYING).
The distribution contains the resulting audio. The synthesizer and voice
model stay on the machine that generated it.

Each of the thirteen utterances was synthesized separately. The title,
the pause before the walk, the sighting of the lighthouse and the ending
have additional silence. The complete mono PCM track has 760,000 samples
at 16 kHz. The 47.500-second SMIL timeline uses those original sample
boundaries. An MP3 container duration can include encoder delay and padding.

FFmpeg 7.1 from the macOS arm64 wheel of
[imageio-ffmpeg 0.6.0](https://pypi.org/project/imageio-ffmpeg/0.6.0/)
encoded the entire track in one pass with libmp3lame at 64 kbit/s.
The SHA-256 digest of `post.mp3` is
`29669e083bab4c095ce7c6afd964b7827b89fdfe08edd01af5cf6456d3c8ce46`.

## Recreate the narration

From `conformance/overlays`, put the two local executables on `PATH` and
run the following check. It writes only to a temporary directory. Other
encoder builds may produce different bytes.

~~~sh
python3 -B - <<'PY'
from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory
import wave
from publication import AUDIO, END_MS, IDS, LINES

pauses = {"title": 435, "p06": 225, "p10": 225, "p12": 450}
with TemporaryDirectory() as work:
    wav, mp3 = Path(work) / "voice.wav", Path(work) / "post.mp3"
    pcm = bytearray()
    for key, line, end in zip(IDS, LINES, END_MS):
        run(["flite", "-voice", "slt", "--setf", "duration_stretch=1.18",
             "-t", line, "-o", wav], check=True)
        with wave.open(str(wav)) as part:
            assert (part.getframerate(), part.getnchannels(), part.getsampwidth()) == (16000, 1, 2)
            pcm.extend(part.readframes(part.getnframes()))
        pcm.extend(bytes(32 * pauses.get(key, 0)))
        assert len(pcm) == 32 * end, key
    with wave.open(str(wav), "wb") as stream:
        stream.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
        stream.writeframes(pcm)
    run(["ffmpeg", "-loglevel", "error", "-i", wav, "-map_metadata", "-1",
         "-codec:a", "libmp3lame", "-ar", "16000", "-ac", "1", "-b:a", "64k",
         "-write_xing", "1", "-id3v2_version", "0", mp3], check=True)
    assert mp3.read_bytes() == AUDIO.read_bytes()
PY
~~~
