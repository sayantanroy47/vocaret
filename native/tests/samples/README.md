# Test audio

16 kHz mono WAV, used by the native and Rust tests and by the demo
(`apps/demo`, "Test audio").

| file | says | exercises |
|---|---|---|
| `a.wav` | "Let's move the session store to Redis, no wait, actually Postgres, and update the useState hook in the composer." | self-correction, vocabulary |
| `b.wav` | "Ask the reviewer agent to check kubectl rollout status for the payment service." | vocabulary |
| `correction-pause.wav` | "Meet on Tuesday." (pause) "No, wait, on Wednesday." | a correction in its own utterance (`JOIN_REPLACE`) |
| `correction-numbers.wav` | "Set the timeout to thirty seconds, sorry, sixty seconds." | weak cue with a parallel repair |
| `spoken-symbols.wav` | "Run npm test dash dash watch, then open source slash components slash app dot tsx and type slash compact." | spoken symbols |

The last three are synthesized (Windows SAPI text-to-speech).
