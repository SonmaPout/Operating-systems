"""Работник: берёт задачи из очереди (Redis Streams) и считает их.

Гарантии доставки «минимум один раз»:
  * сообщение подтверждается (XACK) только после сохранения результата;
  * если работника убили посреди задачи, её через CLAIM_IDLE_MS подберёт другой.

Штатная остановка (SIGTERM от docker stop / rolling update): новые задачи не берём,
текущую доводим до конца, подтверждаем и выходим.
"""
import json
import os
import signal
import threading
import time

import redis

from common import GROUP, HOSTNAME, STREAM, TASK_TTL, factorize, get_redis

CLAIM_IDLE_MS = int(os.environ.get("CLAIM_IDLE_MS", "60000"))  # через сколько «осиротевшая» задача подбирается
BLOCK_MS = int(os.environ.get("BLOCK_MS", "2000"))             # как долго ждать новую задачу за один заход


def log(msg):
    print(f"[worker {HOSTNAME}] {msg}", flush=True)


class Worker:
    def __init__(self, r, consumer=HOSTNAME):
        self.r = r
        self.consumer = consumer
        self.stop = threading.Event()

    def ensure_group(self):
        try:
            self.r.xgroup_create(STREAM, GROUP, id="0", mkstream=True)
        except redis.exceptions.ResponseError as e:
            if "BUSYGROUP" not in str(e):  # группа уже есть — это нормально
                raise

    def next_messages(self):
        # 1) сначала подбираем задачи, брошенные упавшими работниками
        claimed = self.r.xautoclaim(STREAM, GROUP, self.consumer, min_idle_time=CLAIM_IDLE_MS,
                                    start_id="0-0", count=1)[1]
        if claimed:
            return claimed
        # 2) затем читаем новые (блокирующе, но не дольше BLOCK_MS)
        res = self.r.xreadgroup(GROUP, self.consumer, {STREAM: ">"}, count=1, block=BLOCK_MS)
        return [m for _stream, entries in res for m in entries]

    def handle(self, msg_id, fields):
        task_id, key = fields["id"], f"task:{fields['id']}"
        try:
            n = int(fields["number"])
            self.r.hset(key, mapping={"status": "running", "worker": self.consumer})
            t0 = time.monotonic()
            factors = factorize(n)
            took_ms = int((time.monotonic() - t0) * 1000)
            self.r.hset(key, mapping={"status": "done", "worker": self.consumer,
                                      "factors": json.dumps(factors), "took_ms": took_ms})
            self.r.hincrby("stats:done", self.consumer, 1)
            log(f"задача {task_id[:8]}: {n} = {' * '.join(map(str, factors))} ({took_ms} мс)")
        except Exception as e:  # «ядовитая» задача не должна зацикливать очередь
            self.r.hset(key, mapping={"status": "error", "error": str(e)})
            log(f"задача {task_id[:8]} завершилась ошибкой: {e}")
        self.r.expire(key, TASK_TTL)
        self.r.xack(STREAM, GROUP, msg_id)  # подтверждаем только после записи результата

    def run(self):
        ready = False
        while not self.stop.is_set():
            try:
                if not ready:
                    self.ensure_group()
                    ready = True
                    log("запущен, жду задачи")
                for msg_id, fields in self.next_messages():
                    self.handle(msg_id, fields)  # текущая задача всегда доводится до конца
            except redis.exceptions.RedisError as e:
                log(f"проблема с брокером: {e}; повтор через 2 с")
                ready = False  # после перезапуска брокера группу надо проверить заново
                self.stop.wait(2)
        log("остановлен штатно")


def main():
    w = Worker(get_redis())

    def on_signal(signum, _frame):
        log(f"получен сигнал {signum}: заканчиваю текущую задачу и выхожу")
        w.stop.set()

    signal.signal(signal.SIGTERM, on_signal)
    signal.signal(signal.SIGINT, on_signal)
    w.run()


if __name__ == "__main__":
    main()
