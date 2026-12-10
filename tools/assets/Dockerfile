# Data converter for "COMPILAR OPTICRAFT.bat", built once on the player's PC:
# Python (unpacks their own 1.2.5 jar, writes assets.pak) and a static ffmpeg
# from the imageio-ffmpeg package (their .ogg sounds -> DS IMA-ADPCM .wav).
FROM python:3.12-slim
RUN pip install --no-cache-dir imageio-ffmpeg==0.6.0
