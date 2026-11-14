if [[ $- == *i* ]] && ((BASH_VERSINFO[0] > 4 || (BASH_VERSINFO[0] == 4 && BASH_VERSINFO[1] >= 4))) && ! builtin declare -F __osc133_preexec >/dev/null; then
    __osc133_first=1

    __osc133_preexec() {
        printf '\e]133;C\a'
    }

    __osc133_precmd() {
        local status=$?
        if [[ ${__osc133_first-1} == 1 ]]; then
            __osc133_first=0
            return "$status"
        fi
        printf '\e]133;D;%d\a' "$status"
        return "$status"
    }

    __osc133_prompt_end() {
        local tail=${PS1##*[!\\]}
        if (( ${#tail} % 2 )); then
            PS1=$PS1'\'
        fi
        if [[ ${PS1-} != *']133;A'* ]]; then
            PS1='\[\e]133;A\a\]'"${PS1-}"'\[\e]133;B\a\]'
        fi
        return 0
    }

    if [[ ${PS0-} != *"__osc133_preexec"* ]]; then
        if ((BASH_VERSINFO[0] > 5 || (BASH_VERSINFO[0] == 5 && BASH_VERSINFO[1] >= 3))); then
            PS0=${PS0-}'${ __osc133_preexec; }'
        else
            PS0=${PS0-}'$(__osc133_preexec >/dev/tty)'
        fi
    fi
    if [[ -z ${PROMPT_COMMAND-} ]]; then
        PROMPT_COMMAND='__osc133_precmd; __osc133_prompt_end'
    elif [[ $(builtin declare -p PROMPT_COMMAND 2>/dev/null) == "declare -a"* ]]; then
        PROMPT_COMMAND=(__osc133_precmd "${PROMPT_COMMAND[@]}" __osc133_prompt_end)
    else
        PROMPT_COMMAND="__osc133_precmd; ${PROMPT_COMMAND}; __osc133_prompt_end"
    fi
fi
