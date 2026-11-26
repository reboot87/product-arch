import json


def handle_request(params):
    """
    Business handler for /api/* routes.

    Return a JSON document with an optional "status" field; the engine uses it
    as the HTTP status code (default 200). Keeping status codes here means
    business rules can be changed without recompiling the C++ core.
    """
    method = params.get('method', '')
    path = params.get('path', '')
    body = params.get('body', '')

    if path == '/api/hello':
        return json.dumps({"status": 200, "message": "Hello, World!"})
    if path == '/api/data':
        return json.dumps({"status": 200, "data": [1, 2, 3, 4, 5]})
    if path == '/api/echo':
        return json.dumps({"status": 200, "method": method, "body": body})

    # Unknown business route: report 404 instead of a silent 200.
    return json.dumps({"status": 404,
                       "body": json.dumps({"error": "Unknown endpoint",
                                           "path": path})})


if __name__ == '__main__':
    # Local smoke test: python scripts/business_logic.py
    print(handle_request({'method': 'GET', 'path': '/api/hello', 'body': ''}))