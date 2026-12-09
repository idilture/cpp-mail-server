# Build-and-test image (Docker is used ONLY for building/testing; the server
# runs natively on macOS without Docker). Debian images are multi-arch, so
# Apple Silicon pulls a native arm64 image (no emulation).
FROM debian:bookworm-slim AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends g++ cmake make libssl-dev \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt ./
COPY include ./include
COPY src ./src
COPY tests ./tests
COPY benchmarks ./benchmarks
COPY tools ./tools
COPY config ./config
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
 && cmake --build build --parallel 2 \
 && ctest --test-dir build --output-on-failure

FROM debian:bookworm-slim AS runtime
RUN apt-get update \
 && apt-get install -y --no-install-recommends libssl3 \
 && rm -rf /var/lib/apt/lists/*
COPY --from=build /src/build/mail_server /src/build/docker_integration_test /usr/local/bin/
COPY config /app/config
EXPOSE 2525 2110 2143
CMD ["mail_server", "--config", "/app/config/docker.conf"]
