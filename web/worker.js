export default {
  fetch(request, env) {
    const { pathname } = new URL(request.url);
    if (pathname !== "/api" && !pathname.startsWith("/api/")) {
      return env.ASSETS.fetch(request);
    }

    let response;
    if (pathname !== "/api/v1" && pathname !== "/api/v1/") {
      response = Response.json({ error: "Not found" }, { status: 404 });
    } else if (request.method !== "GET" && request.method !== "HEAD") {
      response = Response.json(
        { error: "Method not allowed" },
        { status: 405, headers: { Allow: "GET, HEAD" } },
      );
    } else {
      response = Response.json({ name: "todo", version: "v1" });
    }

    return request.method === "HEAD" ? new Response(null, response) : response;
  },
};
