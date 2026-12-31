# Engine notes (1.10.163)

How the game's Papyrus VM and combat events behave, for the parts RFF depends on. The source is [f4_decomp](https://github.com/momusdigital/f4_decomp), a community decompilation of the 1.10.163 executable. Read there between 2026-12-26 and 2026-12-31.

**Rules for using it**

- **Read it for behaviour; don't copy code from it into RFF.** Its CC0 licence covers only what its contributors wrote, not Bethesda's code.
- **It covers 1.10.163 only.** Check anything that depends on a layout or address separately for Next-Gen.
- **It has no data values**, only addresses for some constants. A few functions contain placeholder calls.
- **Check it against logs.** Only facts with a note in *italics* below have been compared with our in-game logs.

## Papyrus VM

| Fact | Where | Matters for |
|---|---|---|
| The VM counts as over its limit with **more than 200 running or more than 100 suspended** stacks. *Consistent with all 17 separate stack dumps in our logs: each was over one of them* | `0x141373570` | Before 0.16.0 RFF's load level looked only at suspended stacks (250 / 700), so it said `Normal` at the start of 8 of those 17 dumps, once with over 12,000 running. It now uses these limits too |
| The running count **includes** the suspended stacks. *True in all 305 reports in our logs* | `ProcessMessageQueue` `0x142740040` | Relief measures backlog size and drain rate on it |
| A stack dump is logged once the VM has been over a limit for more than 5 s, at most once every 60 s | `GameVM::HandleOverflows` `0x1413776c0` | Dump prevention has about 5 s to act |
| While over a limit, the VM is "overstressed": the resume queue ignores its time budget until it's empty, and overflow stacks resume oldest first instead of newest first | `ProcessResumeQueue` `0x142740330`, `PopNextStackToResume` `0x142741f50` | A likely source of stutter during a backlog. Relief that starts later than this has less to do |
| `fUpdateBudgetMS:Papyrus` is read **every frame**; only the 0.1-10 ms clamp and the log line happen once, at startup. *The startup log line matches; the per-frame read is from the code only* | `GameVM::Update` `0x141372150`, constructor `0x141370d60` | Backlog relief changes the right setting (its effect in game is still untested) |
| `fExtraTaskletBudgetMS:Papyrus` is read at each use too, but in **one place only**, which the main loop calls only in menus and while paused | `0x1413723b0`, passed to `VirtualMachine::UpdateTasklets` `0x142731ec0`; `Main::OnIdle` `0x140d38e60` | In normal play the tasklet budget does nothing. For a backlog only `fUpdateBudgetMS` counts |
| **The game never writes `fUpdateBudgetMS`**; it only reads it | `DAT_143815050` | A value that changes while playing comes from another mod |
| In normal play the VM's update runs as a job after physics, on a worker thread. Each job list has to finish before the next frame's | `0x140cbd860`, `ServingThread::RunJobLists` `0x140cbd190` | The VM's statistics event doesn't arrive on the main thread |
| The frame budget is split: 45% new calls, 40% resuming suspended stacks, the rest cleanup | `VirtualMachine::Update` `0x1427317c0` | |
| New script calls (events included) and results going back to a script wait in one queue of **1,024 entries**, guarded by a lock. The rest go to an overflow list | `QueueFunctionCall` `0x14273db60` | The backlog census (0.18.0) reads both |
| The overflow list is only served once the queue is **empty**, and then **newest first**. Nothing moves entries back into the queue | `PopNextFunctionMessage` `0x142743240` | In a big backlog, some events wait until the very end and scripts see them out of order. The census shows how often that happens |
| Each waiting call keeps its script type and function name until it's served; there is one class for it | `RawFuncCallQuery`, vtable `0x14307d560` | Naming the scripts behind a backlog without a stack dump |
| A script object runs **one call at a time**. A call to a busy object is suspended, and so is a finished call whose caller's object is busy; both are retried every frame. *In the 4 dumps we have in full, nearly all suspended stacks were in these two states and none waited for memory* | `AttemptFunctionCall` `0x14273e810`, `AttemptFunctionReturn` `0x14273f680` | "Suspended" means a queue at one object, not sleeping scripts. Since 0.19.0 the census names the objects |
| Calling out to another object (most game functions included) frees the caller's object, and coming back means waiting for it again | same | Why a short handler that calls one game function still piles up hundreds deep when its event fires fast |
| A game function not marked safe for tasklets doesn't run at once: the call goes to the **same 1,024-entry queue as new events** | `AttemptFunctionCall` | An event flood slows every running script, not only its own. All of RFF's own functions are marked safe |
| In normal play every script with work to do gets **one slice of up to 100 instructions per frame**, spread over the worker threads after the VM's update, with no time limit. Slices only repeat (while the tasklet budget lasts) in menus and while paused | `VirtualMachine::TasksToJobs` `0x14273faf0`, `0x14276e9e0`, `UpdateTasklets` `0x142731ec0` | A script that calculates a lot runs at the speed of the frame rate; no budget changes that |
| No script runs during the VM's update or its statistics event | same | RFF can read script stacks there |
| The scripts about to get a slice are in one list, under the call queue's lock. A script that was cut off at the end of its last slice is marked | `vmTasks` (VM +0x82A0), `CodeTasklet::resumeReason` 1 | The script profile (0.21.0) reads both |
| Timers, line-of-sight checks and distance checks run first, and **their time is taken out of `fUpdateBudgetMS`** | `GameVM::Update` `0x141372150` | Many of those registrations leave less for scripts. Since 0.21.0 the report shows the counts |
| The game sends its own `StatsEvent` from `GameVM` right before each VM update: **all** running script timers (not only the due ones), line-of-sight registrations, distance registrations, object handles in use, and stack memory in use | `GameVM::Update` `0x141372150`; the last one is `memoryPagePolicy.currentMemorySize` (`GameVM` +0xEC) | The VM's own `StatsEvent` comes at the end of the same update, so the time between them is the update's real cost (0.21.0) |
| Every due timer fires each frame. All distance registrations are checked every frame; line-of-sight checks are spread over frames. The shortest timer is 33 ms | same | Thousands of distance registrations cost time in every frame |
| Stack memory: `iMaxAllocatedMemoryBytes` is clamped to 76,800-1,048,576, page sizes to 64-8,192, `iMaxStackDepth` to 50-500 | `0x14271d270` | Larger INI values do nothing. *Our test setup uses 524,288, with no memory waits in its dumps* |
| Before a save the game stops scripts and waits until all have settled, for up to 30 s. *Our logs have 24 freezes, 4 of them for stack dumps; each settled within the same second* | `GameVM::FreezeAndWait` `0x1413732a0` | No fix needed |
| `RegisterForAnimationEvent` **stays registered** after an event (`OnHit` registrations don't). `OnAnimationEvent` gets the actor and the event name, nothing else. *All 324 waiting calls in one dump were `WeaponFire` from the player* | `CallbackList::ReceivedEvent` `0x1412c93a0`, `AnimationEventCallback::Send` `0x1412c8e20` | Calls waiting for the same event are identical, but skipping one means the script never hears of it. The animation gate only merges direct repeats |
| One listener per actor passes on every animation event, under one lock; the same listener wakes scripts paused in `WaitForAnimationEvent`. The game sends itself `GraphDeleting` to clean up | `AnimationCallbacks::ProcessEvent` `0x1412ca100`, `AnimCallbackMgr::ProcessAnimationEvent` `0x1412cbd10`, `ReceivedEvent` `0x1412ca700` | Where RFF hooks in. Events with a paused script and `GraphDeleting` always pass |
| `StatsEvent`'s message count is the number of entries waiting in both | `VirtualMachine::Update` `0x1427317c0` | Tells the census when to look |

## OnHit and OnMagicEffectApply

| Fact | Where | Matters for |
|---|---|---|
| Hit registrations are a map from target to a list, and the list is a map from **script object** to its filters | `CombatEventHandler::ProcessEvent` `0x1412eb7a0` | Limiting only the runaway script, not everyone registered on the target, looks possible |
| A hit registration is used up when it's delivered; one whose filter doesn't match stays | `0x1412eea80` | Confirms the throttle's assumption: a held-back hit doesn't use up the registration |
| After the target itself, the handler also delivers to registrations on the **quest aliases** the target fills | `0x1412eb7a0`, `0x1412ebac0` | Since 0.16.0 RFF looks these up too (1.10.163 only) and reports how many events reach scripts only this way. Before, they were always delivered but never counted, merged or throttled |
| An alias's script handle is its quest's form ID plus the alias ID, the same for reference and collection aliases | `HandlePolicy::GetHandleForObject` `0x1412e2370` | One lookup covers both |
| `abHitBlocked` is set by either block flag (`kBlocked`, `kBlockWithWeapon`) | `0x1412eb7a0` | Fixed in 0.15.1: RFF checked only the first |

## Quests, actor values and globals

| Fact | Where | Matters for |
|---|---|---|
| A quest's current stage only goes up: it's the **highest** stage done so far. Setting a lower stage marks that stage done and leaves the current one alone | `TESQuest::SetStage` `0x1405d71e0`, `TESQuestStage::SetDone` `0x1405f90b0` | Fixed in 0.21.0: `WatchQuest` compared only the current stage, so it missed lower ones. The self-test compares both for every quest |
| `TESQuestStage`: log entries (array), stage number at +0x18, flags at +0x1A (bit 0 done, 1 start-up, 2 shut-down, 3 keep instance) | same | CommonLibF4 only declares the class |
| Papyrus `ModValue` changes the **permanent** modifier, and refuses if the actor value is marked as not changeable by scripts | `0x141409690` | Fixed in 0.21.0: the rule action `ModActorValue` used the temporary modifier |
| The game removes a **temporary** modifier that no active magic effect accounts for | `0x140c73f10` | Why the above was a bug. When exactly this runs isn't known |
| Papyrus `GlobalVariable.SetValue` refuses for a constant global (form flag 0x40) | `0x1413f0a40` | Since 0.21.0 the rule action `SetGlobal` does too |
| `ActorValueInfo`'s flags are at +0x16C on 1.10.163; CommonLibF4 has them 0x40 further on | compared with `ActorValueInfo` in CommonLibF4 | Don't read them through CommonLibF4. RFF doesn't |
