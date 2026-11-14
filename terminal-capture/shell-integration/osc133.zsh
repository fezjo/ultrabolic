if [[ -o interactive ]] && (( ! $+functions[__osc133_preexec] )); then
    autoload -Uz add-zsh-hook 2>/dev/null

    __osc133_state=done

    __osc133_precmd() {
        local code=$?
        if [[ $__osc133_state == running ]]; then
            printf '\e]133;D;%d\a' "$code"
        fi
        __osc133_state=done
        return "$code"
    }

    __osc133_preexec() {
        __osc133_state=running
        printf '\e]133;C\a'
    }

    __osc133_prompt_end() {
        precmd_functions=(${precmd_functions:#__osc133_prompt_end} __osc133_prompt_end)
        local text=${PS1-}
        local tail=${text##*[^%]}
        if (( ${#tail} % 2 )); then
            text=$text%
        fi
        if [[ $text != *']133;A'* ]]; then
            text=$'%{\e]133;A\a%}'"$text"$'%{\e]133;B\a%}'
        fi
        PS1=$text
    }

    add-zsh-hook precmd __osc133_precmd
    add-zsh-hook precmd __osc133_prompt_end
    add-zsh-hook preexec __osc133_preexec
fi
