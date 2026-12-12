import os
import socket

import redis

REDIS_HOST = os.environ.get("REDIS_HOST", "redis")
REDIS_PORT = int(os.environ.get("REDIS_PORT", "6379"))

STREAM = "tasks"
GROUP = "workers"
TASK_TTL = int(os.environ.get("TASK_TTL", "3600"))
MAX_NUMBER = int(os.environ.get("MAX_NUMBER", str(10**17)))

HOSTNAME = socket.gethostname()


def get_redis():
    return redis.Redis(
        host=REDIS_HOST,
        port=REDIS_PORT,
        decode_responses=True,
        socket_connect_timeout=3,
        socket_timeout=10,
    )


def factorize(n):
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
