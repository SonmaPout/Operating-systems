DIR=${SHARED_DIR:-/data}
LOCK=$DIR/.lock      

cur=''            

on_exit() {
    rc=$?
    trap - EXIT
    [ -n "$cur" ] && rm -f -- "$cur"
    exit "$rc"
}
trap on_exit EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM


ID=$(od -An -N16 -tx1 /dev/urandom | tr -d ' \n')
if [ -z "$ID" ]; then
    echo "worker: не удалось сгенерировать идентификатор" >&2
    exit 1
fi

if [ ! -d "$DIR" ]; then
    echo "worker: каталог '$DIR' не существует" >&2
    exit 1
fi

create_file() {
    {
        flock 9 || return 1
        n=1
        while :; do
            case $n in
                ?)  p=00$n ;;
                ??) p=0$n ;;
                *)  p=$n ;;
            esac
            [ -e "$DIR/$p" ] || break
            n=$((n + 1))
        done
        cur=$DIR/$p
        printf '%s\n%s\n' "$ID" "$1" > "$cur"
    } 9>>"$LOCK"
}

remove_file() {
    rm -f -- "$cur"
    cur=''
}

seq=0
while :; do
    seq=$((seq + 1))
    if ! create_file "$seq"; then
        echo "worker: не удалось захватить блокировку '$LOCK'" >&2
        exit 1
    fi
    sleep 1
    remove_file
    sleep 1
done
