const { execFileSync } = require("node:child_process");

const certPath = process.env.STATE_proxy_ca_cert;
if (!certPath) {
    throw new Error("Saved package proxy CA path is not available");
}

execFileSync("sudo", ["rm", "-f", "--", certPath], { stdio: "inherit" });
execFileSync("sudo", ["update-ca-certificates", "--fresh"], { stdio: "inherit" });
