# Tests of the bash completion.
# Usage: bash test_completion.bash <path-to-atch>, with HOME a scratch directory

ATCH=$1
. "$(dirname "$0")/../completions/atch.bash"

# Complete the last argument, and compare the sorted result with the first.
check() {
	local expected=$1 got
	shift
	COMP_WORDS=("$ATCH" "$@")
	COMP_CWORD=$#
	_atch "$ATCH" "${COMP_WORDS[COMP_CWORD]}" "${COMP_WORDS[COMP_CWORD - 1]}"
	got=$(printf '%s\n' ${COMPREPLY[@]+"${COMPREPLY[@]}"} | LC_ALL=C sort | tr '\n' ' ')
	if [[ ${got% } == "$expected" ]]; then
		echo "ok - completion: atch $*|"
	else
		echo "not ok - completion: atch $*|"
		echo "# expected '$expected', got '${got% }'"
	fi
}

# Whether some word is among the results
check_has() {
	COMP_WORDS=("$ATCH" "${@:2}")
	COMP_CWORD=$(($# - 1))
	_atch "$ATCH"
	if [[ " ${COMPREPLY[*]} " == *" $1 "* ]]; then
		echo "ok - completion: atch ${*:2}| has $1"
	else
		echo "not ok - completion: atch ${*:2}| has $1"
		echo "# got '${COMPREPLY[*]}'"
	fi
}

"$ATCH" -q start web sleep 99
"$ATCH" -q start 'my since job' sleep 99
"$ATCH" -q start west true
"$ATCH" -q start since true
for ((i = 0; i < 50; i++)); do
	[[ $("$ATCH" list) == *west* || $("$ATCH" list) == *"since  "* ]] || break
	sleep 0.05
done

all='attach clear current kill list log my\ since\ job new push rename rm run since start tail web west'
check "$all" ''
check "$all" -q ''
check 'rename rm run' r
check 'web west' w
check 'my\ since\ job web' attach ''
check 'my\ since\ job web' a ''
check 'my\ since\ job web' -a ''
check 'my\ since\ job web' kill -f ''
check 'my\ since\ job web' push ''
check 'my\ since\ job' attach my
check 'web' attach -r none -e '^A' w
check 'web' -C 4m attach w
check 'since west' rm ''
check 'since west' start ''
check 'since west' new -q ''
check 'web west' log -n 5 w
check 'web west' tail -f w
check 'web west' rename w
check '' rename web w
check '' attach web w
check '' list w
check '' current w
check '-a' list -
check '-a' rm -
check '-f -n' tail -
check '--force -f' kill -
check '-C -E -R -e -n -q -r -t -z' attach -
check '-C -E -R -e -n -q -r -t -z' web -
check '-C -E -R -e -q -r -t -z' start web -
check '--help --version -C -E -R -e -q -r -t -z' -
check 'ctrl_l none winch' attach -r ''
check 'move none scrollback' -qR ''
check '' attach -e ''
check '' tail -n ''
check '' web -n ''
check_has printf web printf
check_has printf start web -- printf
check_has printf start -C 0 web printf
check_has printf -n web printf
check_has printf -A web printf
check '' start web -- cat w

"$ATCH" -q kill -f web
"$ATCH" -q kill -f 'my since job'
