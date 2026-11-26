# models

## uvq1p5.onnx (4024 PVQ)

- 원본: Google UVQ 1.5 PyTorch 가중치 (`uvq1p5_pytorch/checkpoints/{content,distortion,aggregation}_net.pth`)
  - 저장소: https://github.com/google/uvq
  - 커밋: `67e68337f1e7b41e80f703d97acc7d0777af4c9d` (2026-11-11)
  - 라이선스: Apache-2.0 (저장소 `LICENSE`). 변환본도 같은 라이선스를 따름.
- 변환: `tools/uvq_to_onnx.py` (torch 2.8.0 CPU, onnx 1.18.0, opset 17, TorchScript exporter). 일회용 Python 컨테이너에서만 실행함.
  - 내보내기용 수정 2개(값 동일): `to_dense()` 제거(밀집 텐서에선 no-op), `AdaptiveAvgPool2d` → 같은 결과의 고정 `avg_pool2d`(입력 크기가 1080×1920 고정이라 나누어떨어짐을 assert로 확인).
- 입출력: 입력 `frame` float32 `(1,3,1080,1920)`, RGB, 값 = rgb24 × 2/255 − 1. 출력 `score` `(1,1)`, 1~5.
  전처리는 UVQ `utils/video_reader.py`와 같은 FFmpeg 필터 `fps=N:start_time=0:round=up,scale=w=1920:h=1080:flags=bicubic,format=rgb24`.
- 검증: 원본(수정 전) PyTorch 대비 무작위 입력 1개 + 실제 프레임 16개에서 최대 절대 오차 4.3e-6점(허용 1e-3).
  C++(`pvq_scores`) 결과도 같은 파일에 대해 레퍼런스 파이프라인(ffmpeg CLI + PyTorch) 평균과 소수 3자리까지 같음.
- 크기 32,302,528 바이트, SHA-256 `c8788ceffa1ae02a4362ca9be34f2082f7c554e5babd98f16d6412f6babd68fb`.

다시 만들기: UVQ 저장소를 위 커밋으로 받고 `python -I tools/uvq_to_onnx.py <uvq> models/uvq1p5.onnx`.
실행 시 모델 폴더를 `pvq_scores(video, model_dir)`의 `model_dir`로 넘김.
