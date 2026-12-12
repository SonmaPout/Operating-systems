"""Общие настройки и вычислительная функция для api и worker."""
import os
import socket

import redis

REDIS_HOST = os.environ.get("REDIS_HOST", "redis")
REDIS_PORT = int(os.environ.get("REDIS_PORT", "6379"))

STREAM = "tasks"        # поток (очередь) задач в брокере
GROUP = "workers"       # группа потребителей: каждая задача уходит ровно одному работнику
TASK_TTL = int(os.environ.get("TASK_TTL", "3600"))          # сколько секунд хранить результат
MAX_NUMBER = int(os.environ.get("MAX_NUMBER", str(10**17)))  # ограничение, чтобы задача была не бесконечной

HOSTNAME = socket.gethostname()  # внутри контейнера это его короткий id


def get_redis():
    """Клиент Redis. Подключение ленивое: сам вызов ничего не открывает."""
    return redis.Redis(
        host=REDIS_HOST,
        port=REDIS_PORT,
        decode_responses=True,
        socket_connect_timeout=3,
        socket_timeout=10,
    )


def factorize(n):
    """Разложение на простые множители перебором делителей (CPU-нагрузка).

    Проверяются 2, 3 и числа вида 6k±1. Возвращает отсортированный список,
    например 360 -> [2, 2, 2, 3, 3, 5].
    """
    factors = []
    for p in (2, 3):
        while n % p == 0:
            factors.append(p)
            n //= p
    d, step = 5, 2
    while d * d <= n:
        while n % d == 0:
            factors.append(d)
            n //= d
        d += step
        step = 6 - step
    if n > 1:
        factors.append(n)
    return factors
