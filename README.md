# GBR-CC

This repository contains the implementation for the SIGCOMM 2026 paper:

**Synchronizing with the Scheduler: Dual-Loop Congestion Control for 5G Uplink on Commodity Devices**

## Project Structure

```text
GBR-CC/
├── sender/    Host/phone-side GBR-CC sender implementation
└── receiver/  Cloud-side MsQuic receiver implementation
```

## Components

- `sender/`: GBR-CC sender-side MsQuic implementation, mobile telemetry collection, DIAG parsers, experiment scripts, and sender-side documentation.
- `receiver/`: Cloud/server-side MsQuic receiver implementation and receiver-side documentation.

## Getting Started

```bash
git clone https://github.com/NEMO-LAB-repo/GBR-CC.git
cd GBR-CC
git submodule update --init sender/submodules/openssl receiver/submodules/openssl
```

See `sender/README.md` and `receiver/README.md` for build and run instructions.
