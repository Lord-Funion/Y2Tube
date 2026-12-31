# Y2Tube API v1

The base URL is `https://YOUR-HOST/y2tube`. All responses use `Cache-Control: no-store`. Except for `GET /version`, send `Authorization: Bearer TOKEN`. JSON requests and responses use UTF-8. Error responses have an `error` code, with `retry_after` and `Retry-After` on HTTP 429. Clients should wait before retrying a throttled job submission.

| Method and path | Inputs | Success |
| --- | --- | --- |
| `GET /version` | None | `200` with `version` and `api` |
| `GET /health` | None | `200` with runtime versions, queue counts and YouTube mode |
| `GET /permissions` | None | `200` with `can_add` and `channels` containing `id`, `name` and `removable` |
| `POST /permissions` | JSON `{"action":"add","id":"VIDEO_ID","channel":"CHANNEL_ID","channel_permission":true}` | `200` with selected video metadata after confirmation and source checks |
| `POST /permissions` | JSON `{"action":"resolve","id":"VIDEO_ID","channel":"CHANNEL_ID"}` | `200` with video metadata for an already authorized channel |
| `POST /permissions` | JSON `{"action":"remove","channel":"CHANNEL_ID"}` | `200` with `removed` set to the personal channel ID |
| `GET /channels` | Optional zero-based `offset` | `200` with `total` and up to 48 approved channel records containing `id`, `name` and `count` |
| `GET /uploads` | `channel` ID and optional zero-based `offset` | `200` with `channel`, `total` and up to 24 catalog items for the requested channel |
| `GET /search` | `q`, 1–120 characters and optional zero-based `offset` | `200` with up to 24 `items` and a boolean `more` |
| `GET /info` or `GET /y2tube` at the host root | `id` | `200` with video metadata |
| `GET /thumbnail` | `id` | `200` with an authorized JPEG |
| `POST /download` | JSON `{"id":"VIDEO_ID","quality":360}` | `202` with a job snapshot |
| `GET /status` | `job` | `200` with a job snapshot |
| `GET /file` | `job` and optional zero-based `part` | `200` with the complete MP4 or one part and `Content-Length` |
| `DELETE /file` | `job` | `200` with a job snapshot after cancellation or deletion |

Channel IDs start with `UC` followed by 22 ASCII letters, digits, underscores or hyphens. Personal changes are scoped to the authenticated pairing. Only enabled pairings can add a channel or look up an unindexed video. The server returns 403 for disallowed changes, 409 at the personal channel limit, 422 for rejected metadata and 502 when the upstream lookup fails. Permission requests do not enqueue media transfers.

Video and thumbnail requests require exactly 11 ASCII letters, digits, underscores or hyphens. A video has `id`, `title`, `channel`, `duration` in seconds, `thumbnail` as a boolean, and `qualities` as a list of supported request heights. The YouTube choices are 240, 360 and 480. The available media formats can differ from these choices.

Clients can opt in to the closest compatible resolution with `{"id":"VIDEO_ID","quality":240,"nearest":true,"max_bytes":10737418240}`. The optional byte budget can only lower the server limit. The worker ranks eligible formats by distance from the preferred height, then by lower height, then higher bitrate. Clients can request 720 or 1080 with nearest enabled. These requests allow up to 1080p. Standard requests stay at or below 480p. The job keeps the requested quality and reports the actual height when ready. Without this option the requested quality remains a ceiling for YouTube media.

Jobs have a random lowercase hexadecimal `job` ID, `video`, `quality`, `state`, `bytes`, `total`, `height`, and `error`. The last three fields may be null. Status covers `queued`, `running`, `cancelling`, `ready`, `cancelled` and `failed`. A request with the same token, ID, quality, selection mode and size budget can return the existing unexpired job. This makes submission safe to retry after losing its response. A job belongs to the token that submitted it. Poll every two seconds and use `GET /file` only after `ready`. Job snapshots advertise `part_bytes` (8 MiB). Request `part=0`, then successive parts until exactly `bytes` have been received. The last part may be shorter. Invalid part indexes return 416. Reissue interrupted parts before appending more data. Older clients can still omit `part` to retrieve the full file. `DELETE /file` cancels an active job or removes a ready server copy. A `cancelling` job still reserves resources until the worker acknowledges it.

Common outcomes are `400` invalid input, `401` unauthorized, `404` unknown catalog item or job, `409` file not ready or in use, `410` expired server copy, `413` oversized input, `415` wrong content type, `429` limits reached, `503` service unavailable, and `507` storage reservation unavailable. Request handlers accept only the predefined routes and IDs. Private server paths and extracted media URLs stay on the server.
