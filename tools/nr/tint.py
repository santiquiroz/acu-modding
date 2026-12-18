"""Imprime B-R medio de una captura.

La vista de aguila tine la escena de azul: B-R pasa de ~0 a ~+100, asi que ese numero
dice si la vista esta puesta sin depender de que la tecla haya entrado.
"""
import sys

from PIL import Image, ImageStat

stat = ImageStat.Stat(Image.open(sys.argv[1]).convert("RGB"))
print(f"{stat.mean[2] - stat.mean[0]:.1f}")
