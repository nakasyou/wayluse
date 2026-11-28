/** Input for `queue_file_picker()` (`wayluse picker next`). */
export type QueueFilePickerInput =
  | {
      /** File paths (or `file://` URIs) to return to the next portal FileChooser call. */
      paths: Array<string>
      cancel?: false
    }
  | {
      /** Resolve the next portal FileChooser call as user-cancelled. */
      cancel: true
    }

/** One queued answer returned by `list_file_picker_queue()` (`wayluse picker list`). */
export type FilePickerEntry = {
  /** Zero-based position in the FIFO queue. */
  index: number
  /** Whether this entry cancels the portal dialog instead of returning URIs. */
  cancel: boolean
  /** `file://` URIs queued for this entry (empty when `cancel` is true). */
  uris: Array<string>
}
