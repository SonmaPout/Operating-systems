"""HTTP API: принимает задачи, ставит их в очередь и отдаёт результаты.

Сервис без состояния: всё хранится в Redis, поэтому реплик api может быть сколько угодно.
"""
import json
import time
import uuid

import redis
from flask import Flask, jsonify, request

from common import GROUP, HOSTNAME, MAX_NUMBER, STREAM, TASK_TTL, get_redis

app = Flask(__name__)
r = get_redis()


@app.after_request
def add_served_by(resp):
    # Видно, какая реплика api ответила: удобно для демонстрации балансировки
    resp.headers["X-Served-By"] = HOSTNAME
    return resp


@app.errorhandler(redis.exceptions.RedisError)
def broker_down(_):
    return jsonify(error="брокер недоступен, повторите запрос позже"), 503


@app.get("/health")
def health():
    r.ping()
    return jsonify(status="ok", api=HOSTNAME)


@app.get("/whoami")
def whoami():
    return jsonify(api=HOSTNAME)


@app.post("/tasks")
def create_task():
    body = request.get_json(silent=True)
    n = body.get("number") if isinstance(body, dict) else None
    if isinstance(n, bool) or not isinstance(n, int):
        return jsonify(error='ожидается JSON вида {"number": 123456789}'), 400
    if not 2 <= n <= MAX_NUMBER:
        return jsonify(error=f"число должно быть от 2 до {MAX_NUMBER}"), 400

    task_id = uuid.uuid4().hex
    key = f"task:{task_id}"
    # Сначала карточка задачи, потом сообщение в очередь: работник всегда найдёт карточку
    r.hset(key, mapping={"id": task_id, "number": n, "status": "queued", "created": time.time()})
    r.expire(key, TASK_TTL)
    r.xadd(STREAM, {"id": task_id, "number": n}, maxlen=100000, approximate=True)

    resp = jsonify(id=task_id, status="queued")
    resp.status_code = 202
    resp.headers["Location"] = f"/tasks/{task_id}"
    return resp


@app.get("/tasks/<task_id>")
def get_task(task_id):
    t = r.hgetall(f"task:{task_id}")
    if not t:
        return jsonify(error="задача не найдена (или срок хранения истёк)"), 404
    out = {"id": t["id"], "number": int(t["number"]), "status": t["status"]}
    if "worker" in t:
        out["worker"] = t["worker"]
    if "factors" in t:
        out["factors"] = json.loads(t["factors"])
    if "took_ms" in t:
        out["took_ms"] = int(t["took_ms"])
    if "error" in t:
        out["error"] = t["error"]
    return jsonify(out)


@app.get("/stats")
def stats():
    done = {k: int(v) for k, v in r.hgetall("stats:done").items()}
    out = {"done_by_worker": done, "total_done": sum(done.values())}
    try:
        g = next(x for x in r.xinfo_groups(STREAM) if x["name"] == GROUP)
        out.update(consumers=g.get("consumers"), in_progress=g.get("pending"), waiting=g.get("lag"))
    except (redis.exceptions.ResponseError, StopIteration):
        pass  # поток или группа ещё не созданы (ни один работник не запускался)
    return jsonify(out)
