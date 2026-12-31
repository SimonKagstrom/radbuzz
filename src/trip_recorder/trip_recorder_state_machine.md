# Trip recorder state machine

A trip which is being recorded when the disk is unmounted continues in the same file when it's
mounted again, from the current position.

```mermaid
stateDiagram-v2
    [*] --> WaitForDisk

    WaitForDisk --> Recording : Disk mounted

    Recording --> WaitForDisk : Disk unmounted
```

## States

- **WaitForDisk**: Wait for the disk. Nothing is recorded, but unwritten lines are kept
- **Recording**: Close trips left in current on entry, then record
