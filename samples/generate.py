from PIL import Image, ImageDraw, ImageFont, ImageFilter
import numpy as np
from pathlib import Path

out = Path(__file__).resolve().parent

logo = Image.new("RGBA", (480, 480), (0, 0, 0, 0))
d = ImageDraw.Draw(logo)
d.ellipse((35, 35, 445, 445), outline=(20, 30, 60, 255), width=18)
d.polygon([(240, 85), (105, 245), (375, 245)], fill=(25, 35, 55, 255))
d.rectangle((145, 245, 335, 385), fill=(80, 90, 115, 255))
d.rectangle((215, 295, 265, 385), fill=(0, 0, 0, 0))
d.ellipse((315, 105, 365, 155), fill=(20, 20, 20, 255))
logo.save(out / "logo.png")

w, h = 640, 400
y, x = np.mgrid[0:h, 0:w].astype(np.float32)
t = y / h
sky = np.stack([110 + 130*t, 150 + 100*t, 210 + 35*t], axis=-1)
img = Image.fromarray(np.uint8(np.clip(sky, 0, 255)))
d = ImageDraw.Draw(img)
d.ellipse((445, 45, 535, 135), fill=(255, 245, 205))
d.polygon([(0, 270), (90, 185), (155, 220), (255, 105), (350, 225), (430, 170),
           (535, 255), (640, 190), (640, 400), (0, 400)], fill=(105, 120, 140))
d.polygon([(255, 105), (218, 153), (247, 145), (264, 162), (291, 150)], fill=(235, 235, 230))
d.polygon([(0, 285), (150, 235), (300, 290), (470, 245), (640, 280), (640, 400), (0, 400)],
          fill=(65, 100, 75))
d.rectangle((0, 305, 640, 400), fill=(90, 125, 150))

arr = np.asarray(img).astype(np.float32)
cx, cy, r = 205, 285, 78
mask = (x-cx)**2 + (y-cy)**2 <= r*r
nx, ny = (x-cx)/r, (y-cy)/r
nz = np.sqrt(np.clip(1-nx*nx-ny*ny, 0, 1))
light = np.clip(-0.45*nx - 0.5*ny + 0.74*nz, 0, 1)
sphere = 25 + 215*light
arr[mask] = np.stack([sphere, sphere*0.72, sphere*0.55], axis=-1)[mask]
noise = np.random.default_rng(7).normal(0, 3, (h, w, 1))
Image.fromarray(np.uint8(np.clip(arr+noise, 0, 255))).filter(ImageFilter.GaussianBlur(.6)).save(out / "scene.jpg", quality=92)

# Use the local scikit-image cat photograph if available; otherwise keep the generated scene.
try:
    import skimage
    photo = Path(skimage.__file__).parent / "data" / "chelsea.png"
    if photo.exists():
        Image.open(photo).convert("RGB").save(out / "photo.jpg", quality=92)
except ImportError:
    pass
