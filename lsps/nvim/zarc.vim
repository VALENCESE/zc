" Zarc syntax for Vim/Neovim. Copy to ~/.config/nvim/syntax/zarc.vim
if exists('b:current_syntax') | finish | endif

syn keyword zarcKeyword if else while loop for in return break continue match fail next reach
syn keyword zarcKeyword grab with from class alt trait impl distinct unit test bench as ship pub seed later defer extern
syn keyword zarcOperator and or not is
syn keyword zarcConstant true false nil self
syn keyword zarcType int float bool str void i8 i16 i32 i64 u8 u16 u32 u64 f32 f64 c_int c_char c_void String
syn match zarcType "\<[A-Z][A-Za-z0-9_]*\>"
syn match zarcFunction "\<[a-z_]\w*\ze\s*("
syn match zarcDefine "::"
syn match zarcNumber "\<\d[0-9_]*\(\.\d[0-9_]*\)\=\([eE][+-]\=\d\+\)\=\(ms\|sec\|min\|KB\|MB\|GB\)\=\>"
syn match zarcNumber "\<0[xX][0-9a-fA-F_]\+\>"
syn region zarcString start=+"+ skip=+\\.+ end=+"+ contains=zarcInterp
syn region zarcInterp matchgroup=Special start="{" end="}" contained contains=TOP
syn match zarcComment "--.*$"
syn match zarcExplicit "^--!.*$"

hi def link zarcKeyword Keyword
hi def link zarcOperator Operator
hi def link zarcConstant Constant
hi def link zarcType Type
hi def link zarcFunction Function
hi def link zarcDefine Operator
hi def link zarcNumber Number
hi def link zarcString String
hi def link zarcComment Comment
hi def link zarcExplicit PreProc

let b:current_syntax = 'zarc'
