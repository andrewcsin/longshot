# Native particle effects

The kit writer described the routine's observable behavior and specified a semantic C interface. A separate session received the kit, its header and access to a pass/fail checker. Each folder includes the implementing session's brief. The first FZ amendment runs received an earlier kernel. The project requires an independent implementation from the kit alone, so four fresh sessions replaced those kernels using the amended kits. The game-present checker and its inputs stay on the developer's PC.

| Piece | Kit writer | Kernel in this crate |
|---|---|---|
| gravity | Astra 01a24703-258f-7701-b071-7b1f7b94a55b | gravity-fresh-grok-1 01a24828-3f0a-73a0-90ae-d8ca61fc4f50 |
| pemit | Opus (p2-kit-pemit) | pemit-fresh-opus-1 ad95a298-a2a9-4efe-ae7c-b79d21a9d1ae (amended kit) |
| ecalc | Astra 01a246eb-2107-7563-ba5a-e11b2c62c0c8 | ecalc-sol: 01a24710-b557-75e3-aa2e-77f68ac79f91 |
| erows | Opus (p2-kit-erows) | erows-fresh-sol-1 01a24830-021b-72a1-a9cc-6bb926911eae |
| create | Opus (p2-kit-create) | create-grok: 01a2477c-0a91-7541-8be0-a08b58ef00b5 |
| emission | Astra 01a2472b-b584-72f3-9ebe-cdaefbfdf715 | emission-fresh-astra-1 01a24874-6b9f-7372-9b0b-40287efc9b65 |
| velocity | Astra 01a2472b-b584-7790-8626-4c93108af19d | velocity-astra: 01a247f5-808b-73f0-a440-7a10fa0f3a81 (amended kit) |

Wired in the game: create (index and entries) and velocity. Gravity is slower (179.51 against 169.23 ns a call, the production hook against `main` @ `fe0f4577d`'s lift), left unwired; its kernel and kit stay. Pemit and the emitter update's pieces (ecalc, erows, emission) are unwired as the crate's README says.

The FZ kit amendment was written by Astra (01a24772-5acf-7f72-97e9-97a603c2d9cd). The pemit kit's second amendment (a published word that only feeds one copy's payload) was written by Sol (01a24aaf-6092-7d42-bae3-38bd1cc1a2a1); a fresh session wrote the pemit kernel from that kit alone. The ledger identifies the three Opus kit writers by role and task name only. The earlier wording of an amended spec or interface is beside its current version in an `-as-given.md` file.

The gravity power helper uses Arm optimized-routines v23.01. Its source carries the MIT license and Arm copyright notice. [Arm optimized-routines](https://github.com/ARM-software/optimized-routines/tree/v23.01)
