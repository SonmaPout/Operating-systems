# Один образ для двух типов контейнеров: api (gunicorn) и worker (python worker.py).
# Что запускать, определяет command в compose.yaml.
FROM python:3.12-slim

ENV PYTHONUNBUFFERED=1 \
    PIP_NO_CACHE_DIR=1 \
    PIP_DISABLE_PIP_VERSION_CHECK=1

WORKDIR /app

# Сначала зависимости: слой кэшируется и не пересобирается при правке кода
COPY requirements.txt .
RUN pip install -r requirements.txt

COPY app/ .

# Не запускаем процессы от root
RUN useradd --system --uid 10001 app
USER app

EXPOSE 8000

# По умолчанию — API. Для работника compose переопределяет команду.
CMD ["gunicorn", "--bind", "0.0.0.0:8000", "--workers", "2", "--threads", "4", "api:app"]
