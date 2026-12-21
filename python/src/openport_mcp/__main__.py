# Copyright (c) 2026 OpenPort contributors. MIT License.
import argparse
import os
from openport import Client
from . import STEP_TIMEOUT, create_server


def main():
    parser = argparse.ArgumentParser(description="MCP tools for openport's paper simulator")
    parser.add_argument("--url", default="http://127.0.0.1:8080")
    parser.add_argument("--agent-name", default="openport")
    parser.add_argument("--timeout", type=float, default=30,
                        help=f"seconds to wait for openportd (default: 30); step_replay waits at least {STEP_TIMEOUT}")
    args = parser.parse_args()
    if not 0 < args.timeout < float("inf"):
        parser.error("--timeout must be a positive number of seconds")
    client = Client(args.url, token=os.environ.get("OPENPORT_WRITE_TOKEN"), timeout=args.timeout)
    create_server(client, args.agent_name).run("stdio")


if __name__ == "__main__":
    main()
