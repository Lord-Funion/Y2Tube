<?php
declare(strict_types=1);

ini_set('display_errors', '0');
header('Cache-Control: no-store');
header('X-Content-Type-Options: nosniff');

function respond(int $status, array $body): never {
    http_response_code($status);
    header('Content-Type: application/json; charset=utf-8');
    echo json_encode($body, JSON_THROW_ON_ERROR | JSON_INVALID_UTF8_SUBSTITUTE);
    exit;
}

function problem(int $status, string $error): never {
    respond($status, ['error' => $error]);
}

function streamFile(string $filename, string $type, int $max, int $expected): never {
    $file = @fopen($filename, 'rb');
    if ($file === false || !flock($file, LOCK_SH | LOCK_NB)) {
        problem(404, 'file_unavailable');
    }
    $stat = fstat($file);
    if (!$stat || ($stat['mode'] & 0170000) !== 0100000 || $stat['nlink'] !== 1 ||
        $stat['size'] < 1 || $stat['size'] > $max || $stat['size'] !== $expected) {
        problem(404, 'file_unavailable');
    }
    while (ob_get_level() > 0 && ob_end_clean()) {
        // Stream directly without retaining the response in PHP output buffers.
    }
    if ($type === 'video/mp4' && isset($_GET['part'])) {
        $part = $_GET['part'];
        $chunk = 8 << 20;
        if (!is_string($part) || !preg_match('/\A[0-9]{1,4}\z/D', $part) ||
            (int)$part * $chunk >= $expected) {
            problem(416, 'invalid_part');
        }
        $offset = (int)$part * $chunk;
        $length = min($chunk, $expected - $offset);
        if (fseek($file, $offset) !== 0) {
            problem(503, 'file_unavailable');
        }
        header('Content-Type: ' . $type);
        header('Content-Length: ' . $length);
        stream_copy_to_stream($file, fopen('php://output', 'wb'), $length);
        fclose($file);
        exit;
    }
    header('Content-Type: ' . $type);
    header('Content-Length: ' . $stat['size']);
    fpassthru($file);
    fclose($file);
    exit;
}

try {
    if (PHP_INT_SIZE < 8) {
        problem(503, 'large_file_support_required');
    }
    $root = dirname(__DIR__);
    $path = explode('?', $_SERVER['REQUEST_URI'] ?? '', 2)[0];
    $method = $_SERVER['REQUEST_METHOD'] ?? '';
    $routes = [
        '/y2tube' => ['GET' => 'info'],
        '/y2tube/info' => ['GET' => 'info'],
        '/y2tube/search' => ['GET' => 'search'],
        '/y2tube/channels' => ['GET' => 'channels'],
        '/y2tube/uploads' => ['GET' => 'uploads'],
        '/y2tube/permissions' => ['GET' => 'permissions', 'POST' => 'permission'],
        '/y2tube/download' => ['POST' => 'download'],
        '/y2tube/status' => ['GET' => 'status'],
        '/y2tube/file' => ['GET' => 'file', 'DELETE' => 'cancel'],
        '/y2tube/thumbnail' => ['GET' => 'thumbnail'],
        '/y2tube/health' => ['GET' => 'health'],
        '/y2tube/version' => ['GET' => 'version'],
    ];
    if (!isset($routes[$path])) {
        problem(404, 'not_found');
    }
    $operation = $routes[$path][$method] ?? null;
    if ($operation === null) {
        header('Allow: ' . implode(', ', array_keys($routes[$path])));
        problem(405, 'method_not_allowed');
    }
    $config = json_decode(file_get_contents($root . '/config.json'), true, 16, JSON_THROW_ON_ERROR);
    if (($config['require_https'] ?? true) && ($_SERVER['HTTPS'] ?? '') !== 'on') {
        problem(403, 'https_required');
    }
    if ($operation === 'version') {
        respond(200, ['version' => '1.8.0', 'api' => 1]);
    }
    $header = $_SERVER['HTTP_AUTHORIZATION'] ?? $_SERVER['REDIRECT_HTTP_AUTHORIZATION'] ?? '';
    if (!preg_match('/\ABearer ([A-Za-z0-9_-]{43,128})\z/D', $header, $match)) {
        header('WWW-Authenticate: Bearer');
        problem(401, 'unauthorized');
    }
    $owner = hash('sha256', $match[1]);
    $authorized = false;
    foreach ($config['token_hashes'] as $hash) {
        $authorized = hash_equals($hash, $owner) || $authorized;
    }
    if (!$authorized) {
        problem(401, 'unauthorized');
    }
    $input = $_GET;
    if ($operation === 'download' || $operation === 'permission') {
        if (!preg_match('#\Aapplication/json(?:\s*;|\z)#i', $_SERVER['CONTENT_TYPE'] ?? '')) {
            problem(415, 'expected_json');
        }
        $body = file_get_contents('php://input', false, null, 0, 1025);
        if ($body === false || strlen($body) > 1024) {
            problem(413, 'body_too_large');
        }
        try {
            $input = json_decode($body, true, 8, JSON_THROW_ON_ERROR);
        } catch (JsonException) {
            problem(400, 'invalid_json');
        }
        if (!is_array($input)) {
            problem(400, 'invalid_json');
        }
    }
    $pipes = [];
    $child = proc_open([$config['python'], $root . '/service.py', 'request'], [
        0 => ['pipe', 'r'], 1 => ['pipe', 'w'], 2 => ['file', $root . '/state/php-child.log', 'a'],
    ], $pipes, $root);
    if (!is_resource($child)) {
        problem(503, 'runtime_unavailable');
    }
    fwrite($pipes[0], json_encode([$owner, $operation, $input], JSON_THROW_ON_ERROR));
    fclose($pipes[0]);
    stream_set_timeout($pipes[1], $operation === 'permission' ? 32 : 8);
    $output = stream_get_contents($pipes[1], 131073);
    $timedOut = stream_get_meta_data($pipes[1])['timed_out'];
    fclose($pipes[1]);
    if ($timedOut || $output === false || strlen($output) > 131072) {
        proc_terminate($child);
        proc_close($child);
        problem(503, 'runtime_unavailable');
    }
    if (proc_close($child) !== 0) {
        problem(503, 'runtime_unavailable');
    }
    [$status, $response] = json_decode($output, true, 32, JSON_THROW_ON_ERROR);
    if ($status === 429) {
        header('Retry-After: ' . $response['retry_after']);
    }
    if ($status === 200 && $operation === 'file') {
        streamFile($root . '/state/media/' . $response['job'] . '.mp4', 'video/mp4',
            $config['max_bytes'], $response['bytes']);
    }
    if ($status === 200 && $operation === 'thumbnail') {
        streamFile($root . '/artwork/' . $response['id'] . '.jpg', 'image/jpeg', 262144, $response['bytes']);
    }
    respond($status, $response);
} catch (Throwable $e) {
    error_log('Y2Tube request failed (' . get_class($e) . ')');
    problem(503, 'service_unavailable');
}
