# Сервис распределённой факторизации чисел

Клиент отправляет число, сервис раскладывает его на простые множители. Расчёт тяжёлый для CPU,
поэтому выигрыш от добавления работников виден сразу.

## Архитектура

```
              ┌────────┐      ┌──────────────┐      ┌─────────┐      ┌──────────────┐
 клиент ────► │ nginx  │ ───► │ api  × N     │ ───► │  redis  │ ◄─── │ worker × M   │
   :8080      │ балан- │      │ (реплики)    │      │ брокер  │      │ (реплики)    │
              │ сировщик│      └──────────────┘      │ Streams │      └──────────────┘
              └────────┘                             └─────────┘
```

| Контейнер | Роль | Реплики | Образ |
|---|---|---|---|
| `nginx` | входная точка, балансирует запросы между `api` | 1 | nginx |
| `api` | принимает задачи, ставит в очередь, отдаёт результаты (без состояния) | 3 | factor-service |
| `worker` | берёт задачи из очереди и считает | 4 | factor-service (тот же образ) |
| `redis` | **брокер** (Redis Streams, группа потребителей) и хранилище результатов | 1 | redis |

Требования задания:
- **Не менее двух типов контейнеров и брокер:** `api`, `worker`, `nginx` плюс брокер `redis`.
- **Горизонтальное масштабирование и балансировка:** реплицируются и `api` (nginx раздаёт запросы по кругу),
  и `worker` (брокер раздаёт каждую задачу ровно одному свободному работнику).

## Запуск

```sh
docker compose up -d --build
curl -s localhost:8080/whoami
```

### Проверка балансировки и масштабирования

```sh
sh demo.sh             
docker compose logs nginx | tail        

docker compose up -d --scale worker=8 --scale api=5  
```

### Ручной вызов API

```sh
curl -s -X POST localhost:8080/tasks -H 'Content-Type: application/json' -d '{"number": 9999999999999937}'
curl -s localhost:8080/tasks/<id>
curl -s localhost:8080/stats
```

| Метод и путь | Назначение |
|---|---|
| `POST /tasks` `{"number": N}` | поставить задачу (2 ≤ N ≤ 10¹⁷), ответ `202` и `id` |
| `GET /tasks/<id>` | статус `queued`/`running`/`done`/`error`, множители, какой работник считал |
| `GET /stats` | сколько задач выполнил каждый работник, сколько в работе и в ожидании |
| `GET /whoami` | какая реплика `api` ответила (также заголовок `X-Served-By`) |
| `GET /health` | проверка связи с брокером |

## Бесперебойная работа

- **Штатная остановка.** По `SIGTERM` работник перестаёт брать новые задачи, доделывает текущую, подтверждает её и выходит.
  `stop_grace_period: 30s` даёт на это время.
- **Крах работника (`docker kill`).** Задача остаётся в «ожидающих» брокера, и через `CLAIM_IDLE_MS` (60 с) её подбирает другой работник.
  Подтверждение (`XACK`) отправляется только после записи результата, поэтому задачи не теряются (доставка «минимум один раз»).
- **Переживает перезапуск брокера.** Работники и `api` переподключаются сами, данные Redis лежат в томе `redis-data`.
- **Горячее обновление в Swarm.** Образ собирается заранее, затем:

```sh
docker build -t factor-service:1.0 .
docker swarm init
docker stack deploy -c compose.yaml factor
docker build -t factor-service:1.1 .
docker service update --image factor-service:1.1 factor_worker
docker service update --image factor-service:1.1 factor_api
docker service scale factor_worker=8
```

## Остановка и очистка

```sh
docker compose down           
docker compose down -v         
```

## Структура

```
compose.yaml   Dockerfile   nginx.conf   requirements.txt   demo.sh
app/common.py  общие настройки и функция факторизации
app/api.py     HTTP API (Flask + gunicorn)
app/worker.py  работник очереди
```
