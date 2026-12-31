# Tile cache state machine

The tiles, the API key and the visited regions are all on the disk, so nothing is loaded or
downloaded until it's mounted. Tiles which are already in memory are shown in both states.

```mermaid
stateDiagram-v2
    [*] --> WaitForDisk

    WaitForDisk --> Running : Disk mounted

    Running --> WaitForDisk : Disk unmounted
```

## States

- **WaitForDisk**: Wait for the disk. Tiles requested by the UI are requested again afterwards
- **Running**: Read the API key and the regions on entry, then load and download tiles
