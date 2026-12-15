# hello: the smallest figOS Link host

Pairs with a device, serves the figOS app `hello`, answers `ping` with the time in ms, pushes `time` when the device
connects and every 10 s. Forty lines: `hello.ts`.

It needs Node.js 23.6 or newer. On Linux, first add `keyStore: "file"` to the `Host.open` call in `hello.ts`, because
the library has no default key store there (`link/README.md`, Setup).

Run every command from the root of this repository:

```bash
npm install --prefix link/js                  # once: the library's dependencies
node link/examples/hello/hello.ts pair [HOST:PORT]   # a device in pairing mode (or bin/figos link test pair); compare the codes, answer y
node link/examples/hello/hello.ts             # serve, in the foreground
node link/examples/hello/hello.ts forget      # forget every device it paired with
bin/figos link test check --app hello && bin/figos link test run link/examples/hello/hello.figlink
```

figOS has no figOS app called `hello`: on a real device the pairing screen lists it as "Not installed", and the fake
device (`bin/figos link test`) plays its side.
