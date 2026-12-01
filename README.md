# DFSS — Healthcare-Aware Distributed File Storage System

A research prototype integrating adaptive replication, priority-based recovery and encrypted healthcare file management with a C++ distributed storage engine.

## Overview

DFSS distributes files across five storage services. It assigns redundancy according to clinical priority and recent access frequency, and schedules repairs according to data-loss risk and clinical importance. The Python healthcare CLI provides patient management, authentication, encryption and limited medical interoperability.

## Architecture

```mermaid
flowchart TD
    U[Healthcare user] --> H[Python healthcare CLI]
    H --> DB[(SQLite and local encryption key)]
    H --> C[C++ storage client]
    C --> M[Master :9000]
    M --> W[(Metadata snapshot and WAL)]
    M --> N1[Node 1 :9001]
    M --> N2[Node 2 :9002]
    M --> N3[Node 3 :9003]
    M --> N4[Node 4 :9004]
    M --> N5[Node 5 :9005]
    C -. Chunk transfers .-> N1 & N2 & N3 & N4 & N5
```

The master handles metadata, placement, heartbeat monitoring and repair scheduling. Clients transfer chunks directly to storage nodes. Each storage service has its own persistent Docker volume. All services in the evaluated deployment run on one physical host.

## Repository structure

```text
DFSS_Docker/
├── engine.cpp       # C++17 storage engine and CLI
├── healthcare.py    # Python healthcare application
├── CMakeLists.txt   # Native build configuration
├── Dockerfile       # Container image definition
├── compose.yaml     # Master, five nodes and client
├── exchange/        # Host/container file exchange and test evidence
└── README.md
```

## Prerequisites

- Docker Desktop or Docker Engine with Docker Compose v2.
- Terminal with access to the project directory.
- Internet access for the initial container dependency installation.
- Synthetic medical data only; this prototype is not intended for real patient records.

## Installation and startup

Open a terminal in the directory containing `compose.yaml`. On the original macOS deployment:

```bash
cd ~/Downloads/DFSS_Docker
mkdir -p exchange
```

Ensure the Dockerfile contains the following build dependencies. The earlier image definition omitted the complete build toolchain.

```dockerfile
FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential cmake libssl-dev python3 python3-cryptography \
    python3-pydicom ca-certificates \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY engine.cpp CMakeLists.txt healthcare.py ./
RUN cmake -S . -B build && cmake --build build -j2
ENV DFSS_DOCKER=1
```

Build the shared image before starting the nodes:

```bash
docker compose build master
docker compose up -d --pull never
sleep 10
docker compose ps
docker compose run --rm client ./build/dfss status 9000
```

Expected status: ports 9001–9005 report `UP`. If not, inspect `docker compose logs master` and `docker compose logs node1`.

## Storage CLI

```bash
printf 'Synthetic DFSS test record\n' > exchange/demo.txt
docker compose run --rm client ./build/dfss upload 9000 demo.txt /exchange/demo.txt 3
docker compose run --rm client ./build/dfss ls 9000
docker compose run --rm client ./build/dfss policy 9000
docker compose run --rm client ./build/dfss download 9000 demo.txt /exchange/demo_recovered.txt
shasum -a 256 exchange/demo.txt exchange/demo_recovered.txt
```

Matching hashes indicate identical file contents. On Linux, `sha256sum` can be used instead. Remote names must not contain whitespace. Use a new remote name when uploading changed content. Raw engine uploads are not encrypted by the healthcare layer.

## Healthcare CLI

```bash
docker compose run --rm client python3 healthcare.py
```

On first launch, create the `admin` password (at least 12 characters), then log in. Subsequent launches reuse the persisted account.

| Choice | Action |
|---|---|
| 1 | Register synthetic patient (admin) |
| 2 | Add user: admin, doctor or viewer (admin) |
| 3 | Grant patient access (admin) |
| 4 | Upload encrypted record (admin or authorised doctor) |
| 5 | Download and decrypt authorised record |
| 6 | List accessible records |
| 7 | Show cluster status and policies |
| 8 | View recent audit entries (admin) |
| 9 | Export basic FHIR DocumentReference |
| 0 | Exit |

Example: register a new synthetic patient `DEMO001`, choose upload, enter the patient ID, `/exchange/demo.txt`, and priority `3`. Save the generated record ID. Choose download, enter that ID and a new output path `/exchange/medical_demo_recovered.txt`. The healthcare download refuses to overwrite an existing output file. Use choice 9 with the same record ID to inspect FHIR output. To demonstrate access control, create a doctor account, test access before granting the patient, then grant access as admin and repeat.

## Core algorithms

### Chunk placement and integrity

- Files are divided into 1 MiB chunks identified by SHA-256 hashes.
- Consistent hashing uses 32 virtual positions per storage node.
- Nodes verify hashes on writes; clients verify hashes during retrieval.
- Upload commits are idempotent for matching metadata. Conflicting reuse of a remote name is rejected.

### Adaptive replication

| Clinical priority | Base target RF | Hot target RF |
|---|---:|---:|
| 1 — Routine | 2 | 3 |
| 2 — Diagnostic | 3 | 4 |
| 3 — Emergency | 4 | 5 |

Base RF = clinical priority + 1. The hot state adds one replica to the target. A rolling 60-second access window enters the hot state at five accesses and exits at one or fewer. Intermediate counts retain the previous state (hysteresis). Actual placement depends on healthy nodes; target RF is not proof of physical replica count.

### Priority-based repair

```text
score = 100*C + 40*D + min(50, 5*A) + min(120, W) + 1000*I
```

C = clinical priority; D = replica deficit; A = cumulative access count; W = waiting time in seconds; I = 1 when only one healthy replica remains, otherwise 0. Jobs are sorted by descending score. Repair placement also considers node load. Weights are heuristic, not learned or optimised. Heartbeats are sent every 2 seconds; failure timeout is 6 seconds. The repair loop runs approximately every 2 seconds plus processing time; periodic integrity scrubbing is configured at 60 seconds.

### Metadata durability

The master persists a checksum-protected full-state WAL before replacing the metadata snapshot atomically. A valid WAL can be replayed on startup. Abrupt restart durability was tested; explicit WAL replay was not independently demonstrated.

### Healthcare security

AES-256-GCM encrypts medical file contents before storage using a random 12-byte nonce and record ID as associated data. Passwords use salted PBKDF2-HMAC-SHA256 (600,000 iterations). SQLite holds users, grants, patient and record metadata, and audit entries. The CLI checks a 900-second session expiry. DICOM extraction is limited to modality, Study Instance UID and SOP Instance UID; FHIR export is a basic DocumentReference JSON object.

## Demonstration and testing

### Access-aware replication

With all five nodes UP, upload a fresh emergency file and download it five times within 60 seconds:

```bash
docker compose run --rm client ./build/dfss upload 9000 hot_demo.txt /exchange/demo.txt 3
for i in 1 2 3 4 5; do
  docker compose run --rm client ./build/dfss download 9000 hot_demo.txt /exchange/hot_demo_$i.txt
done
docker compose run --rm client ./build/dfss policy 9000
sleep 65
docker compose run --rm client ./build/dfss policy 9000
```

Expected target RF: 4 → 5 → 4. Use a fresh remote name if repeating the experiment.

### Storage-node failure

```bash
docker compose stop node1
sleep 15
docker compose run --rm client ./build/dfss status 9000
docker compose logs --tail=50 master
docker compose run --rm client ./build/dfss download 9000 demo.txt /exchange/failure_recovered.txt
shasum -a 256 exchange/demo.txt exchange/failure_recovered.txt
docker compose start node1
```

Look for `[NODE DOWN]`, `[REPAIR START]` and `[REPAIR OK]`. Repair activity depends on placement and replica deficits. Restore the node even if a test fails.

### Master crash recovery (test deployment only)

```bash
docker compose run --rm client ./build/dfss ls 9000
docker compose kill -s SIGKILL master
docker compose start master
sleep 10
docker compose run --rm client ./build/dfss ls 9000
docker compose run --rm client ./build/dfss policy 9000
docker compose logs --tail=30 master
```

Compare metadata listings before and after restart. This does not guarantee that WAL replay was exercised.

## Experimental results

| Metric | Observed result |
|---|---|
| Native benchmark completion before optimisation | 14/27 (51.85%) |
| Native benchmark completion after optimisation | 27/27 (100%) |
| Completion improvement | 48.15 percentage points |
| Integrity of successful post-optimisation trials | 27/27 |
| Docker emergency target RF | 4 → 5 → 4 |
| First repair start after node-down detection | 173 ms |
| Individual logged repair duration | 3–74 ms |
| Metadata entries retained after master crash | 8/8 |
| Nodes reconnected after master restart | 5/5 |

The optimisation reduced master lock contention during repair RPCs and adjusted the scrub interval. Native benchmark: sequential tests, three trials per size/priority combination, one physical host; not an encrypted healthcare or multi-host benchmark.

### Median throughput after optimisation (MiB/s)

| Size | Priority | Upload | Download |
|---|---:|---:|---:|
| 1 MiB | 1 | 28.13 | 18.22 |
| 1 MiB | 2 | 22.46 | 20.50 |
| 1 MiB | 3 | 19.26 | 22.53 |
| 5 MiB | 1 | 53.00 | 24.57 |
| 5 MiB | 2 | 43.36 | 27.99 |
| 5 MiB | 3 | 40.37 | 29.34 |
| 10 MiB | 1 | 31.34 | 14.43 |
| 10 MiB | 2 | 59.97 | 29.29 |
| 10 MiB | 3 | 49.62 | 32.76 |

Compared with a hypothetical fixed RF of 3, logical target copy counts differ by −33.3% for routine, 0% for diagnostic, +33.3% for emergency and +66.7% for hot emergency. These are analytical comparisons, not measured physical disk usage. Some experiments reused identical file contents, so content-addressed chunks may be shared. No controlled FIFO baseline or full recovery-time measurement was performed.

## Persistence, shutdown and troubleshooting

```bash
docker compose down
docker compose up -d --pull never
```

Named volumes preserve storage chunks, master metadata and healthcare state. **Do not use `docker compose down -v` unless intentionally deleting all project data.** A source ZIP is not a backup of named volumes; preserve healthcare database and encryption key together with the storage and master volumes. Do not publish keys, credentials, patient data or sensitive logs.

- Image pull denied: build master first, then start with `--pull never`.
- CMake compiler/make error: use the corrected Dockerfile above and run `docker compose build --no-cache master`.
- File not found: put the file in host `exchange/` and use `/exchange/filename` inside the client.
- Download denied: verify patient grants, role and record ID.
- Node unavailable: inspect status and service logs; ensure sufficient live nodes for the requested base RF.

## Limitations and future work

Single master, single physical host, no engine-level authentication or TLS, locally stored encryption key, plaintext application metadata, non-tamper-proof audit log, no physical replica garbage collection, limited DICOM/FHIR support, and no formal regulatory compliance. Future work includes Raft consensus, multi-host deployment, TLS, centralised key management, controlled FIFO comparisons, explicit WAL crash-injection tests and data-driven policy tuning. DFSS is a rule-based prototype, not a trained ML system.

## Academic documentation

The accompanying technical report and presentation describe the architecture, algorithms, evaluation and limitations. Add author, supervisor and institution details as required by the submission guidelines. No software license has been selected in this README.
