# Test audio

16 kHz mono WAV, used by the native and Rust tests and by the playground
(`apps/playground`, "Test audio").

| file | says | exercises |
|---|---|---|
| `a.wav` | "Let's move the session store to Redis, no wait, actually Postgres, and update the useState hook in the composer." | self-correction, vocabulary |
| `b.wav` | "Ask the reviewer agent to check kubectl rollout status for the payment service." | vocabulary |
| `correction-pause.wav` | "Meet on Tuesday." (pause) "No, wait, on Wednesday." | a correction in its own utterance (`JOIN_REPLACE`) |
| `correction-numbers.wav` | "Set the timeout to thirty seconds, sorry, sixty seconds." | weak cue with a parallel repair |
| `command-replace.wav` | "We should store the sessions in the cache." (pause) "Replace cache with Redis." | a voice command (`VOCARET_COMMAND_REPLACE`) |
| `command-list.wav` | "Before merging: run the tests, update the changelog and ping the planner." (pause) "Make that a numbered list." | `VOCARET_COMMAND_NUMBERED_LIST` |
| `command-lines.wav` | "First, the build is green." (pause) "New line." (pause) "Second, the docs are updated." | `VOCARET_COMMAND_NEW_LINE` |
| `spoken-symbols.wav` | "Run npm test dash dash watch, then open source slash components slash app dot tsx and type slash compact." | spoken symbols |

All but `a.wav` and `b.wav` are synthesized (Windows SAPI text-to-speech).
