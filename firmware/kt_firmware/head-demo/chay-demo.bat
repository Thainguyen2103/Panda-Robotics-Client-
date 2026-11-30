@echo off
chcp 65001 >nul
rem Ten cua so: head_demo.py chi nhan phim lai xe (giu W/A/S/D) khi cua so nay / cua so camera dang duoc chon
title MOON head-demo
cd /d "%~dp0"
echo === MOON: hoi thoai va di chuyen ===
echo (Nho dong Serial Monitor truoc)
echo.
if not exist .venv\Scripts\python.exe (
  echo Tao moi truong Python lan dau, mat vai phut...
  py -3.12 -m venv .venv || py -3.14 -m venv .venv || goto :loi
)
.venv\Scripts\python.exe -c "import cv2, mediapipe, numpy, requests, serial; import google.genai" >nul 2>&1
if errorlevel 1 (
  .venv\Scripts\python.exe -m pip install --quiet -r tools\requirements.txt || goto :loi
)
set "demo_mode=--voice-only"
set "live_mode=--continuous-live"
for %%A in (%*) do if /i "%%~A"=="--with-camera" set "demo_mode="
for %%A in (%*) do if /i "%%~A"=="--legacy-live" set "live_mode="
for %%A in (%*) do if /i "%%~A"=="--motion-test" set "live_mode="
if defined demo_mode goto :launch
if defined MOON_VISION_MODEL_DIR goto :run
if not exist models\emotion-ferplus-8.onnx if exist ..\..\..\models\vision\emotion-ferplus-8.onnx (
  set "MOON_VISION_MODEL_DIR=%CD%\..\..\..\models\vision"
  goto :run
)
if not exist models mkdir models
if not exist models\face_detection_yunet_2023mar.onnx curl -L -o models\face_detection_yunet_2023mar.onnx https://github.com/opencv/opencv_zoo/raw/main/models/face_detection_yunet/face_detection_yunet_2023mar.onnx
if not exist models\emotion-ferplus-8.onnx curl -L -o models\emotion-ferplus-8.onnx https://github.com/onnx/models/raw/main/validated/vision/body_analysis/emotion_ferplus/model/emotion-ferplus-8.onnx
if not exist models\face_landmarker.task curl -L -o models\face_landmarker.task https://storage.googleapis.com/mediapipe-models/face_landmarker/face_landmarker/float16/latest/face_landmarker.task
:run
set "emotion_dir=%MOON_VISION_MODEL_DIR%"
if not defined emotion_dir set "emotion_dir=%CD%\models"
set "selected_emotion=ferplus-custom-v1/model/CoordConvNeXt_seed2026_best.onnx"
if not defined MOON_EMOTION_MODEL if exist "%emotion_dir%\ferplus-custom-v1\model\CoordConvNeXt_seed2026_best.onnx" set "MOON_EMOTION_MODEL=%selected_emotion%"
:launch
.venv\Scripts\python.exe tools\head_demo.py %* %demo_mode% %live_mode% --dashboard --live-conversation --voice-motion --no-remote --brain off --vision-cloud off --volume 0.7
set "moon_exit=%ERRORLEVEL%"
pause
exit /b %moon_exit%
:loi
echo LOI cai dat. Kiem tra Python va thu cai lai thu vien.
pause
