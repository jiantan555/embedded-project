from __future__ import annotations

import asyncio
import time
import uuid
from typing import Any


class CommandTimeout(Exception):
    """The board did not poll/ack within the operation window."""

    def __init__(self, box_id: str, command_type: str, timeout_s: float) -> None:
        super().__init__(f"command {command_type} for {box_id} timed out after {timeout_s}s")
        self.box_id = box_id
        self.command_type = command_type
        self.timeout_s = timeout_s


class CommandManager:
    """Per-box command queue with TTL and ack correlation.

    One in-flight command per box is enforced by a per-box lock around
    enqueue→ack. The long-poll endpoint only reads from the queue.
    """

    def __init__(self, ttl_s: int = 60) -> None:
        self.ttl_s = ttl_s
        self._queues: dict[str, asyncio.Queue[dict[str, Any]]] = {}
        self._futures: dict[str, asyncio.Future[dict[str, Any]]] = {}
        self._locks: dict[str, asyncio.Lock] = {}

    def _queue(self, box_id: str) -> asyncio.Queue[dict[str, Any]]:
        queue = self._queues.get(box_id)
        if queue is None:
            queue = asyncio.Queue()
            self._queues[box_id] = queue
        return queue

    def _lock(self, box_id: str) -> asyncio.Lock:
        lock = self._locks.get(box_id)
        if lock is None:
            lock = asyncio.Lock()
            self._locks[box_id] = lock
        return lock

    @staticmethod
    def new_command(command_type: str, payload: dict[str, Any]) -> dict[str, Any]:
        return {
            "id": f"c_{uuid.uuid4().hex}",
            "type": command_type,
            "payload": payload,
            "ts": int(time.time()),
        }

    async def enqueue(
        self,
        box_id: str,
        command_type: str,
        payload: dict[str, Any] | None = None,
        *,
        timeout_s: float,
        wait_for_ack: bool = True,
    ) -> dict[str, Any]:
        """Queue a command and (optionally) wait for its ack.

        Returns the ack envelope `{command_id, status, result}` when waiting,
        or the command dict when `wait_for_ack` is false.
        """

        command = self.new_command(command_type, payload or {})
        async with self._lock(box_id):
            future: asyncio.Future[dict[str, Any]] | None = None
            if wait_for_ack:
                future = asyncio.get_running_loop().create_future()
                self._futures[command["id"]] = future
            await self._queue(box_id).put(command)
            if future is None:
                return command
            try:
                ack = await asyncio.wait_for(future, timeout=timeout_s)
                return {
                    "command_id": command["id"],
                    "type": command_type,
                    "status": ack.get("status", "error"),
                    "result": ack.get("result") or {},
                }
            except TimeoutError as exc:
                raise CommandTimeout(box_id, command_type, timeout_s) from exc
            finally:
                self._futures.pop(command["id"], None)

    async def next_command(self, box_id: str, wait_s: float) -> dict[str, Any] | None:
        """Long-poll for the next non-stale command."""

        queue = self._queue(box_id)
        deadline = time.monotonic() + max(0.0, wait_s)
        while True:
            try:
                command = queue.get_nowait()
            except asyncio.QueueEmpty:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    return None
                try:
                    command = await asyncio.wait_for(queue.get(), timeout=remaining)
                except TimeoutError:
                    return None
            if int(time.time()) - int(command["ts"]) > self.ttl_s:
                # Dropped before delivery. The waiting future will time out.
                continue
            return command

    def resolve_ack(self, command_id: str, status: str, result: dict[str, Any] | None) -> bool:
        future = self._futures.get(command_id)
        if future is None or future.done():
            return False
        future.set_result({"status": status, "result": result or {}})
        return True

    def pending_count(self, box_id: str) -> int:
        return len(self._futures)
