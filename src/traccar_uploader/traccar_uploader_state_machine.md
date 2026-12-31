# Traccar uploader state machine

Both the configuration file and the trips are on the disk, so everything starts with that. The
configuration is imported each time the disk is mounted, if it has changed.

```mermaid
stateDiagram-v2
    [*] --> WaitForDisk

    WaitForDisk --> ImportConfiguration : Disk mounted

    ImportConfiguration --> WaitForWifi : Done

    WaitForWifi --> WaitForDisk : Disk unmounted
    WaitForWifi --> Uploading : Wifi connected

    Uploading --> Idle : Everything uploaded
    Uploading --> UploadFailed : Failed

    Idle --> WaitForDisk : Disk unmounted
    Idle --> WaitForWifi : Wifi disconnected
    Idle --> Uploading : New compacted trip

    UploadFailed --> WaitForDisk : Disk unmounted
    UploadFailed --> WaitForWifi : Wifi disconnected
    UploadFailed --> Uploading : After 5 minutes, or new compacted trip
```

## States

- **WaitForDisk**: Wait for the disk to be mounted
- **ImportConfiguration**: Import `traccar.txt` to the configuration, if it has changed
- **WaitForWifi**: Wait for a wifi connection
- **Uploading**: Upload all pending trips
- **Idle**: Nothing left to upload
- **UploadFailed**: The server is probably unreachable, so wait before trying again
