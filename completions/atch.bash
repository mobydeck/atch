# bash completion for atch                                 -*- shell-script -*-
#
# "make install" puts this file where bash-completion finds it. Without
# bash-completion, source it from ~/.bashrc. Works with bash 3.2 and later, and
# with zsh after "autoload -U bashcompinit && bashcompinit".

# Print the names of sessions, one per line.
# Usage: _atch_sessions <atch> running|ended|all
_atch_sessions() {
	local filter

	case $2 in
	running) filter='/\[exited\]$/d; /\[stale\]$/d' ;;
	ended) filter='/\[exited\]$/!{ /\[stale\]$/!d; }' ;;
	*) filter= ;;
	esac
	"$1" -q list -a 2>/dev/null </dev/null |
		sed -n -e "$filter" -e 's/^\(.*[^ ]\) *since .*/\1/p'
}

# Complete the current word from lines on stdin, which may contain spaces.
_atch_reply() {
	local line

	while IFS= read -r line; do
		if [[ $line == "$cur"* ]]; then
			printf -v line %q "$line"
			COMPREPLY+=("$line")
		fi
	done
}

_atch() {
	local atch=${1/#\~\//$HOME/} cur=${COMP_WORDS[COMP_CWORD]}
	local cmd= option= options sessions= word
	local args=0 first=0 i
	local commands='attach new start run push kill clear log tail list rm
		rename current'

	COMPREPLY=()

	# Find the command and count its arguments before the current word. If one
	# of them starts the program to run, 'first' is its position. 'option' is
	# set if the current word is the argument of an option.
	for ((i = 1; i < COMP_CWORD; i++)); do
		word=${COMP_WORDS[i]}
		case $cmd:$word in
		:-a) cmd=attach ;;	# the old syntax
		:-A) cmd=open ;;
		:-c) cmd=new ;;
		:-n) cmd=start ;;
		:-N) cmd=run ;;
		:-p) cmd=push ;;
		:-k) cmd=kill ;;
		*:--)
			if ((args)); then
				first=$((i + 1))
				break
			fi
			;;
		*:-[erRC] | *:-[qEzt][erRC] | attach:-n | new:-n | open:-n | \
			log:-n | tail:-n | log:-fn | tail:-fn)
			option=$word
			((++i < COMP_CWORD)) && option=
			;;
		*:-*) ;;
		:a) cmd=attach ;;
		:n) cmd=new ;;
		:s) cmd=start ;;
		:p) cmd=push ;;
		:k) cmd=kill ;;
		:l | :ls) cmd=list ;;
		:*)
			if [[ " "${commands//[[:space:]]/ }" " == *" $word "* ]]; then
				cmd=$word
			else
				cmd=open args=1
			fi
			;;
		*)
			if ((++args == 2)); then
				first=$i
				break
			fi
			;;
		esac
	done

	# The argument of an option
	case $option in
	-*r)
		COMPREPLY=($(compgen -W 'none ctrl_l winch' -- "$cur"))
		return
		;;
	-*R)
		COMPREPLY=($(compgen -W 'none move scrollback' -- "$cur"))
		return
		;;
	-*) return ;;
	esac

	# The program to run in the session
	case $cmd in
	open | new | start | run)
		((!first && args)) && [[ $cur != -* ]] && first=$COMP_CWORD
		if ((first)); then
			# Let bash-completion do it, if there is one.
			if [[ $(type _comp_command_offset 2>&1) == *function* ]]; then
				_comp_command_offset "$first"
			elif [[ $(type _command_offset 2>&1) == *function* ]]; then
				_command_offset "$first"
			elif ((first == COMP_CWORD)); then
				COMPREPLY=($(compgen -c -- "$cur"))
			fi
			return
		fi
		;;
	esac

	if [[ $cur == -* ]]; then
		case $cmd in
		'') options='-e -E -r -R -z -q -t -C --help --version' ;;
		attach | new | open) options='-e -E -r -R -z -q -t -C -n' ;;
		start | run) options='-e -E -r -R -z -q -t -C' ;;
		kill) options='-f --force' ;;
		log | tail) options='-f -n' ;;
		list | rm) options=-a ;;
		*) options= ;;
		esac
		COMPREPLY=($(compgen -W "$options" -- "$cur"))
		return
	fi

	((args)) && return
	case $cmd in
	'')
		COMPREPLY=($(compgen -W "$commands" -- "$cur"))
		sessions=all
		;;
	attach | push | kill) sessions=running ;;
	new | start | run | rm) sessions=ended ;;
	open | clear | log | tail | rename) sessions=all ;;
	esac
	if [[ $sessions ]]; then
		_atch_reply < <(_atch_sessions "$atch" "$sessions")
	fi
}

# The default is to complete file names, for sessions given by their path.
complete -o default -F _atch atch
