"""Hash the same 8-bit NV12 planes as the hardware decoder, with no dithering."""
import hashlib
import subprocess
import sys
for path in sys.argv[1:]:
    pix = 'nv12' if 'avcb.' in path else 'p010le'
    with subprocess.Popen(['ffmpeg', '-v', 'error', '-xerror','-i',path,'-pix_fmt',pix,'-f','rawvideo','-'], stdout=subprocess.PIPE) as proc:
        h = hashlib.sha256()
        n = 0
        while block := proc.stdout.read(1<<20):
            if pix == 'p010le':
                if len(block) % 2:
                    raise ValueError("incomplete sample")
                block = block[1::2]
            h.update(block)
            n += len(block)
        if proc.wait() or not n:
            raise ValueError(path)
        print(h.hexdigest(),path,n)
