# Documentation

| Document | What it covers |
|---|---|
| [running.md](running.md) | Running programs from Terminal, every setting, and how the app prepares programs |
| [tools.md](tools.md) | Building, testing, the generators and the surveys |
| [game-fixes.md](game-fixes.md) | Fixes for bugs in particular games |
| [architecture.md](architecture.md) | Memory, calls between guest and host, threads, the loader, the interpreter, Objective-C |
| [performance.md](performance.md) | The arm64 translator, start-up, memory, and what each speed-up measured |
| [metal-gl.md](metal-gl.md) | OpenGL on Metal |
| [compatibility.md](compatibility.md) | How coverage is measured and widened, and what each framework family covers |
| [bridges.md](bridges.md) | How to write a bridge |
| [lion.md](lion.md) | Checking 32Silicon against a real Mac OS X 10.7.5 |
| [clean-room.md](clean-room.md) | What may inform the code |
| [bridges/](bridges/) | Notes on bridges to functions macOS still has |
| [specs/](specs/) | Specifications of the functions that only 32-bit macOS had |
| [website/](website/) | The source of https://jacksondam.com/32Silicon/ (`npm install`, then `npm run dev`) |

## Reading the specifications

Each file in `specs/` was written before the code it describes, and the code was then written from it. Every phase in them is implemented. They are kept as they were, as a record of where each behaviour comes from, so parts of them look back:

- "What exists today", and the "Today" column of the test tables, describe the code before that work.
- Tests named `.expected.pending` have since been renamed to `.expected`.
- Short commit numbers refer to the development history, which is not part of the published repository.
