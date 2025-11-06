# hydra

Hydra is a simple tool that opens up an array of _pairs_ of server tcp
sockets.  Any data received on either one of a given pair is forwarded
to the other half of the pair, and vice-versa.

The same effect can be achieved with use of `nc` but this is more
convenient when multiple pairs are required, as well as for providing
simple logging.

## Why?

This tool is useful for complex test environments where multiple
independent software components all want to talk to each other.

In the normal case, you would have to arrange for some components to be
"servers" and others to be "clients" (from a network perspective) and
often this arrangement is not a natural it for the actual behavior of
the programs. Furthermore, you need to arrange for the "servers" to start
first and the "clients" to start only once the servers are running. And
if a given piece of software wants to be a "client" to some things and a
"server" for others, your life has just gotten much more complicated.

What hydra does is, by being a server, and a simple one at that, is
let all your components be clients. Simple start hydro first and then
start up all your software components. They can each connect to hydra
when they are ready and disconnect at any time.

## Socket pairing

When starting hydra you need to specify how many pairs of sockets you
want.  By default, hydra will let the OS choose port numbers for you,
and they will appear random. The actual ports used are printed as a json
string so that programs that need to use them can find them. There is also
a commmand line option to write out the list of pairs to a `.json` file.

Alternatively, you can tell hydra to just number sockets from a given
starting port, incrementing. For example, if you speciicy `-c 10 -s
8000`, you will get pairs like `[8000,80010], [8001,80011], [8002,80012]
... [8009,8019]` This is convenient since your clients don't need to
read a file to find out where they should connect, but it has a major
drawback: you test infra needs to be smart enough to start parallel test
instances with different socket ranges.  Also, if programs crash or hang,
the OS may hold these sockets open longer than you'd like, making the
next run of your tests fail.

## Control Channel

You can optionally designate one pair of sockets as a control
channel. This can be used to turn logging on and off for any of the
other channels, or to exit the program gracefully.

## Usage

```
Usage:
  hydra [OPTION?], tcp port reflector

Help Options:
  -h, --help              Show help options

Application Options:
  -c, --count             Number of pairs to create
  -l, --control           Port to use for control channel
  -q, --quiet-mask        Mask of ports *not* to log
  -s, --start-port        number for starting port, randomized if absent or 0
  -f, --port-filename     File to write a JSON object of ports
```

## Building

A simple meson.build is provided, but you should have no trouble using
any build system, with this one-file program. Note that it uses `glib`
so you'll need those deps installed on your system.

