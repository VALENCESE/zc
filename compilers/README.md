# Compiler adapters

This folder will hold small data files, one per C compiler, that teach `zc` how to drive that
compiler (its flags, and which C features it supports). `zc` looks here when it cannot find a
compiler it knows. Nothing in this folder is used yet; see section 2.1 of the language spec in the
`zarc` repository for the planned format.
