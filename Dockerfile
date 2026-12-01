FROM debian:bookworm-slim

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    cmake \
    libssl-dev \
    python3 \
    python3-cryptography \
    python3-pydicom \
    ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app

COPY engine.cpp CMakeLists.txt healthcare.py ./

RUN cmake -S . -B build && cmake --build build -j2

ENV DFSS_DOCKER=1
