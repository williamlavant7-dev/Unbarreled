# Makes every app icon from icon_source.png (the barrel on a transparent background, square):
#   icon_1024.png, icon.ico, icon.icns   - the barrel alone (Windows, macOS, Linux, the release's icon.png)
#   icon_ios_1024.png                    - on white: iOS wants an opaque icon and rounds the corners itself
#   android mipmap-*/ic_launcher_*.png   - adaptive layers (the 1024 canvas is the 108 dp layer, the launcher shows the
#                                          middle 66 dp; white background from values/ic_launcher_background.xml)
# Run from the repository root: python docs/icon/make_icons.py   (needs Pillow)
from PIL import Image, ImageFilter

D = 'docs/icon/'
RES = 'android/app/src/main/res/'
src = Image.open(D + 'icon_source.png').convert('RGBA')


def placed(scale, size=1024, back=(0, 0, 0, 0)):
    out = Image.new('RGBA', (size, size), back)
    s = round(size * scale)
    art = src.resize((s, s), Image.LANCZOS)
    out.alpha_composite(art, ((size - s) // 2, (size - s) // 2))
    return out


icon = placed(0.94)
icon.save(D + 'icon_1024.png')
icon.save(D + 'icon.ico', sizes=[(s, s) for s in (16, 24, 32, 48, 64, 128, 256)])
icon.save(D + 'icon.icns')
placed(0.84, back=(255, 255, 255, 255)).convert('RGB').save(D + 'icon_ios_1024.png')

fg = placed(0.62)
# themed icon (Android 13): only the alpha counts - the barrel's outline with the U (its strong red and yellow) cut out
mono = Image.new('RGBA', fg.size, (0, 0, 0, 0))
badge = fg.convert("RGB")
r, g, b = (c.load() for c in badge.split())
alpha = fg.getchannel('A')
a = alpha.load()
for y in range(fg.size[1]):
    for x in range(fg.size[0]):
        red = r[x, y] > 170 and g[x, y] < 70 and b[x, y] < 70
        yellow = r[x, y] > 220 and g[x, y] > 210 and b[x, y] < 80
        if red or yellow:
            a[x, y] = 0
mono.putalpha(alpha.filter(ImageFilter.MedianFilter(7)))
for name, px in (('mdpi', 108), ('hdpi', 162), ('xhdpi', 216), ('xxhdpi', 324), ('xxxhdpi', 432)):
    fg.resize((px, px), Image.LANCZOS).save(f'{RES}mipmap-{name}/ic_launcher_foreground.png')
    mono.resize((px, px), Image.LANCZOS).save(f'{RES}mipmap-{name}/ic_launcher_monochrome.png')
