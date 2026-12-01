"""Quantize a PBL4 FER model for ESP32-S3 and compare it with ONNX on held-out faces."""

import argparse
import hashlib
import json
from pathlib import Path
from tempfile import TemporaryDirectory

import cv2
import numpy as np
import onnx
import onnxruntime as ort
import torch
from esp_ppq.api import espdl_quantize_onnx
from esp_ppq.executor import TorchExecutor


def image_tensor(image):
    return cv2.resize(image, (64, 64), interpolation=cv2.INTER_LINEAR).astype(np.float32)[None, None]


def read_split(path, limit, seed):
    with np.load(path) as data:
        images = data['images']
        labels = data['targets'].argmax(axis=1)
    order = np.random.default_rng(seed).permutation(len(images))[:limit]
    return images[order], labels[order]


def without_input_normalization(source, output):
    model = onnx.shape_inference.infer_shapes(onnx.load(str(source)))
    nodes = list(model.graph.node)
    divide = next(node for node in nodes if node.op_type == 'Div' and node.input[0] == 'pixels')
    subtract = next(node for node in nodes if node.op_type == 'Sub' and node.input[0] == divide.output[0])
    constants = {tensor.name: onnx.numpy_helper.to_array(tensor) for tensor in model.graph.initializer}
    for node in nodes:
        if node.op_type == 'Constant':
            for attr in node.attribute:
                if attr.name == 'value':
                    constants[node.output[0]] = onnx.numpy_helper.to_array(attr.t)
    for name, expected in ((divide.input[1], 127.5), (subtract.input[1], 1)):
        value = constants.get(name)
        if value is None or value.size != 1 or float(value.item()) != expected:
            raise ValueError('The firmware normalization requires pixels / 127.5 - 1.')
    graph = onnx.utils.Extractor(model).extract_model([subtract.output[0]], [model.graph.output[0].name])
    graph.graph.input[0].name = 'signed_pixels'
    for node in graph.graph.node:
        for index, name in enumerate(node.input):
            if name == subtract.output[0]:
                node.input[index] = 'signed_pixels'
    onnx.checker.check_model(graph)
    onnx.save(graph, str(output))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('onnx_model', type=Path)
    parser.add_argument('train_split', type=Path)
    parser.add_argument('test_split', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--calibration-images', type=int, default=512)
    parser.add_argument('--test-images', type=int, default=768)
    parser.add_argument('--quant-type', choices=('w8a8', 'w8a16', 'w16a16'), default='w8a8')
    parser.add_argument('--external-normalization', action='store_true')
    args = parser.parse_args()
    if args.train_split.resolve() == args.test_split.resolve():
        parser.error('Use a held-out split for evaluation.')
    if args.calibration_images < 8 or args.test_images < 1:
        parser.error('Select at least eight calibration images and one test image.')

    torch.set_num_threads(3)
    torch.manual_seed(2026)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    calibration, _ = read_split(args.train_split, args.calibration_images, 2026)
    def quantized_pixels(pixels):
        return pixels / 127.5 - 1 if args.external_normalization else pixels

    samples = [torch.from_numpy(quantized_pixels(image_tensor(image))) for image in calibration]
    with TemporaryDirectory(prefix='moon-fer-') as temporary:
        model = args.onnx_model
        if args.external_normalization:
            model = Path(temporary) / 'normalized_input.onnx'
            without_input_normalization(args.onnx_model, model)
        graph = espdl_quantize_onnx(
            onnx_import_file=str(model), espdl_export_file=str(args.output),
            calib_dataloader=samples, calib_steps=len(samples), input_shape=[1, 1, 64, 64],
            inputs=[samples[0]], device='cpu', target='esp32s3', quant_type=args.quant_type,
            error_report=False, export_test_values=True,
        )
    executor = TorchExecutor(graph=graph, device='cpu')
    options = ort.SessionOptions()
    options.intra_op_num_threads = 2
    reference = ort.InferenceSession(str(args.onnx_model), options, providers=['CPUExecutionProvider'])
    input_name = reference.get_inputs()[0].name
    test, labels = read_split(args.test_split, args.test_images, 2027)
    original, quantized = [], []
    for image in test:
        pixels = image_tensor(image)
        original.append(int(reference.run(None, {input_name: pixels})[0].argmax()))
        quantized.append(int(executor.forward(torch.from_numpy(quantized_pixels(pixels)))[0].argmax()))
    original, quantized = np.asarray(original), np.asarray(quantized)
    report = {
        'input_model': args.onnx_model.name,
        'input_sha256': hashlib.sha256(args.onnx_model.read_bytes()).hexdigest(),
        'output_sha256': hashlib.sha256(args.output.read_bytes()).hexdigest(),
        'output_bytes': args.output.stat().st_size,
        'target': 'esp32s3',
        'format': args.quant_type,
        'external_normalization': args.external_normalization,
        'calibration_samples': len(samples),
        'held_out_samples': len(test),
        'onnx_top1': float(np.mean(original == labels)),
        'quantized_top1': float(np.mean(quantized == labels)),
        'top1_agreement': float(np.mean(original == quantized)),
        'happy_recall_onnx': float(np.mean(original[labels == 1] == 1)) if np.any(labels == 1) else None,
        'happy_recall_quantized': float(np.mean(quantized[labels == 1] == 1)) if np.any(labels == 1) else None,
    }
    report_text = json.dumps(report, indent=2) + '\n'
    args.output.with_suffix('.report.json').write_text(report_text, encoding='utf-8')
    print(report_text)


if __name__ == '__main__':
    main()
