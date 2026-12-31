# Grammar

Various diffmonger commands need to accept vector arguments
in a way that is not well supported by the traditional `getopt` grammar.
In order to eliminate any potential for quoting bugs,
diffmonger introduces a new grammar,
which is defined in eBNF notation as:

       argv = subcommandargv { <$> subcommandargv }
       subcommandargv = subcommandname { <$> param }
       param = paramname paramvalue
       paramvalue = ":" [assignvalue { <$> assignvalue }]
                  | "=" value { <$> assignvalue }
                  | "+=" value
       assignvalue = "=" value

where `argv` is the input arguments array
(i.e., as represented by `argc`/`argv` in `main()`),
`<$>` represents advancing to the next element in the `argv` array,
and `value` represents arbitrary data (binary or otherwise).

In cases where there are no vector arguments,
this grammar results in a mix between `git` style subcommands and `dd` style argument processing:

       command param1:=value sub-command param2:=value

However, it is possible for either parameter to unambiguously accept a vector of arguments:

       command param1:=value1 =value2 =value3 sub-command param2:=value1 =value2 =value3

It is also possible for a parameter to accept a zero-vector argument:

       command param:

This is distinct to accepting a single empty-string argument:

       command param:=

The colon in the `:=` syntax for initiating a vector assignment is optional if the argument
is not the empty vector, in which case the grammar exactly mimics that of `dd`,
other than for accepting sub-commands:

       command param1=value sub-command param2=value

Additionally, to facilitate scripting, it is possible to append to and/or reset existing vector arguments:

       command param+=value1 param+=value2 param+=value3 param=newvalue1 param+=newvalue2

In the above, `param` was initially assigned the vector `[value1, value2, value3]`,
but was then reassigned with the vector `[newvalue1, newvalue2]`.
This is useful in scripts that let the user append additional arguments to a command:

       command param="default value" "${USERARGS[@]}"

(using bash syntax for appending each element of the bash `USERARGS`
variable to the end of the command arguments).
For bash scripts that seek to assign a parameter from a vector bash variable,
the pattern substitution syntax can be used:

       command param:"${paramvalues[@]/#/=}"

This allows assignment of arbitrary vector values from bash variables without any
risk of shell escaping issues. Similar syntaxes are available in other shells.
The same syntax can be used to append to an already set parameter:

       command param=initial0 =initial1 "${additionalvalues[@]/#/param+=}"

A parameter belongs to the nearest command before it:
in `diffmonger-zfs restore R=/srv/repo nolock=true dataset=pool/x`,
every parameter is `restore`'s. The top level has none:
each command that uses a repository is given it as its own `R`.

## Help

Every command has a subcommand `help`, which shows its page instead of running it:

       diffmonger-zfs help                    # the top-level page: every command
       diffmonger-zfs restore help            # restore's page

At a terminal the page is shown by `man`, at the terminal's width;
otherwise, or where `man` cannot show it, it is printed as plain text.
The same pages are installed as man pages (`diffmonger-zfs-restore(1)`).
Asking for help does nothing else: no repository is opened,
whatever `R` says, and the command's parameters are not checked,
so `help` can be added to a command line that is half written.
Nothing may follow it.
An error in the command line names what is wrong
and ends with the command line that shows the page to read.
