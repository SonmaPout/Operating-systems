#!/bin/sh
# Демонстрация: балансировка между репликами api и распределение задач между работниками.
# Использование: ./demo.sh [число_задач]        (по умолчанию 12)
# Нужен только curl.

BASE=${BASE:-http://localhost:8080}
N=${1:-12}
NUM=${NUM:-9999999999999937}   # большое простое число: каждая задача считается ~2 с

echo "== 1. Балансировка nginx между репликами api (9 запросов, X-Served-By)"
i=0
while [ "$i" -lt 9 ]; do
    curl -s -D - -o /dev/null "$BASE/whoami" | tr -d '\r' | sed -n 's/^[Xx]-[Ss]erved-[Bb]y: //p'
    i=$((i + 1))
done | sort | uniq -c

echo
echo "== 2. Отправляем $N задач (число $NUM)"
ids=''
i=0
while [ "$i" -lt "$N" ]; do
    id=$(curl -s -X POST "$BASE/tasks" -H 'Content-Type: application/json' \
         -d "{\"number\": $NUM}" | sed -n 's/.*"id": *"\([0-9a-f]*\)".*/\1/p')
    [ -n "$id" ] || { echo "не удалось создать задачу (сервис запущен?)"; exit 1; }
    ids="$ids $id"
    i=$((i + 1))
done

echo "== 3. Ждём выполнения"
start=$(date +%s)
while :; do
    finished=0
    for id in $ids; do
        curl -s "$BASE/tasks/$id" | grep -q '"status": *"done"' && finished=$((finished + 1))
    done
    echo "   готово $finished из $N"
    [ "$finished" -eq "$N" ] && break
    [ $(( $(date +%s) - start )) -gt 300 ] && { echo "таймаут ожидания"; exit 1; }
    sleep 1
done
echo "   всего: $(( $(date +%s) - start )) с (для числа по умолчанию один работник считал бы около $((N * 2)) с)"

echo
echo "== 4. Сколько задач выполнил каждый работник"
curl -s "$BASE/stats"
echo
