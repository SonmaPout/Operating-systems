KEYWORD='Output: '

tmpdir=''    
partial=''  
child=''     

die() {
    code=$1
    shift
    echo "build.sh: $*" >&2
    exit "$code"
}

on_exit() {
    rc=$?

    trap - EXIT HUP INT QUIT PIPE TERM

    if [ -n "$child" ]; then
        kill -TERM "$child" 2>/dev/null
        wait "$child" 2>/dev/null
    fi
    [ -n "$partial" ] && rm -f -- "$partial"
    [ -n "$tmpdir" ] && rm -rf -- "$tmpdir"
    exit "$rc"
}

trap on_exit EXITк
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 131' QUIT
trap 'exit 141' PIPE
trap 'exit 143' TERM

run() {
    "$@" &
    child=$!
    wait "$child"
    rc=$?
    child=''
    return "$rc"
}

find_tool() {
    for t in "$@"; do
        if command -v "$t" >/dev/null 2>&1; then
            echo "$t"
            return 0
        fi
    done
    return 1
}

[ $# -eq 1 ] || die 1 "использование: $0 исходный_файл"
src=$1

[ -f "$src" ] && [ -r "$src" ] || die 2 "файл '$src' не существует или недоступен на чтение"

srcdir=$(dirname -- "$src")
srcfile=$(basename -- "$src")

outname=$(sed -n "/$KEYWORD/{s/^.*$KEYWORD[[:space:]]*//;p;q;}" "$src" \
          | awk '{print $1}')

outname=${outname%\*/}

[ -n "$outname" ] || die 3 "в '$src' не найден комментарий '$KEYWORD имя_файла'"

case $outname in
    */*)  die 3 "имя '$outname' не должно содержать '/' (результат кладётся рядом с исходником)" ;;
    -*|.|..) die 3 "недопустимое имя конечного файла: '$outname'" ;;
esac
[ "$outname" != "$srcfile" ] || die 3 "конечный файл совпадает с исходным ('$outname')"


case $srcfile in
    *.c)
        kind=c
        tool=$(find_tool cc gcc clang) || die 5 "не найден компилятор C (cc/gcc/clang)"
        ;;
    *.cpp|*.cc|*.cxx|*.C)
        kind=cpp
        tool=$(find_tool c++ g++ clang++) || die 5 "не найден компилятор C++ (c++/g++/clang++)"
        ;;
    *.tex)
        kind=tex
        tool=$(find_tool pdflatex xelatex lualatex) || die 5 "не найден TeX (pdflatex/xelatex/lualatex)"
        ;;
    *)
        die 4 "неподдерживаемый тип файла '$srcfile' (ожидается .c, .cpp/.cc/.cxx или .tex)"
        ;;
esac

tmpdir=$(mktemp -d "${TMPDIR:-/tmp}/build.XXXXXX") || die 6 "не удалось создать временный каталог"
[ -d "$tmpdir" ] || die 6 "mktemp не создал каталог"

srcdir_abs=$(cd -- "$srcdir" && pwd) || die 2 "не удалось перейти в каталог '$srcdir'"
outpath=$srcdir_abs/$outname

cd -- "$srcdir_abs" || die 2 "не удалось перейти в каталог '$srcdir_abs'"

case $kind in
    c|cpp)
        built=$tmpdir/a.out
        run "$tool" -O2 -o "$built" "$srcfile" || die 7 "ошибка компиляции '$srcfile'"
        ;;
    tex)
        base=${srcfile%.*}
        built=$tmpdir/$base.pdf
        log=$tmpdir/tex.log
        for pass in 1 2; do
            if ! run "$tool" -interaction=nonstopmode -halt-on-error \
                     -output-directory "$tmpdir" "$srcfile" >"$log" 2>&1; then
                tail -n 20 "$log" >&2
                die 7 "ошибка обработки TeX-файла '$srcfile' (проход $pass)"
            fi
        done
        ;;
esac

[ -f "$built" ] || die 8 "сборка завершилась без ошибок, но результат не создан"


partial=$outpath.tmp.$$
cp -- "$built" "$partial" || die 9 "не удалось записать '$partial'"
mv -f -- "$partial" "$outpath" || die 9 "не удалось создать '$outpath'"
partial=''

echo "build.sh: готово: $outpath"
exit 0
