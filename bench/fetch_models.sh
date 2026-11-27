#!/bin/bash
# Downloads the whisper.cpp candidate models (sizes/hashes from HF tree API).
set -u
PY="B:/Github Projects/parlance/.tools/venv/Scripts/python.exe"
F="B:/Github Projects/parlance/bench/fetch.py"
M="B:/Github Projects/parlance/models"
R="https://huggingface.co/ggerganov/whisper.cpp/resolve/main"
while read -r name size sha; do
  "$PY" -I "$F" "$M/$name" "$R/$name" "$size" "$sha"
done <<LIST
ggml-tiny.bin 77691713 be07e048e1e599ad46341c8d2a135645097a538221678b7acdd1b1919c6e1b21
ggml-base.bin 147951465 60ed5bc3dd14eea856493d334349b405782ddcaf0028d4b5df4088345fba2efe
ggml-small.bin 487601967 1be3a9b2063867b937e64e2ec7483364a79917e157fa98c5d94b5c1fffea987b
ggml-small-q5_1.bin 190085487 ae85e4a935d7a567bd102fe55afc16bb595bdb618e11b2fc7591bc08120411bb
ggml-medium-q5_0.bin 539212467 19fea4b380c3a618ec4723c3eef2eb785ffba0d0538cf43f8f235e7b3b34220f
ggml-large-v3-turbo.bin 1624555275 1fc70f774d38eb169993ac391eea357ef47c88757ef72ee5943879b7e8e2bc69
ggml-large-v3-turbo-q8_0.bin 874188075 317eb69c11673c9de1e1f0d459b253999804ec71ac4c23c17ecf5fbe24e259a1
ggml-large-v3-turbo-q5_0.bin 574041195 394221709cd5ad1f40c46e6031ca61bce88931e6e088c188294c6d5a55ffa7e2
LIST
