use crate::wayland_server_core::ClientState;
use cxx::CxxString;
use wayland_backend::protocol::ProtocolError;
use wayland_server::{backend::ClientId, Client, DisplayHandle};

/// A C++ friendly wrapper around a wayland [Client] object.
#[derive(Clone)]
pub struct WaylandClient {
    client: Client,
    handle: DisplayHandle,
}

impl WaylandClient {
    pub fn new(client: Client, handle: DisplayHandle) -> Self {
        WaylandClient { client, handle }
    }

    /// Retrieve the pid of the client.
    pub fn pid(&self) -> Result<i32, Box<dyn std::error::Error>> {
        Ok(self
            .client
            .get_credentials(&self.handle)
            .map_err(|e| format!("Failed to get client credentials: {e}"))?
            .pid)
    }

    /// Retrieve the uid of the client.
    pub fn uid(&self) -> Result<u32, Box<dyn std::error::Error>> {
        Ok(self
            .client
            .get_credentials(&self.handle)
            .map_err(|e| format!("Failed to get client credentials: {e}"))?
            .uid)
    }

    /// Retrieve the gid of the client.
    pub fn gid(&self) -> Result<u32, Box<dyn std::error::Error>> {
        Ok(self
            .client
            .get_credentials(&self.handle)
            .map_err(|e| format!("Failed to get client credentials: {e}"))?
            .gid)
    }

    /// Retrieve the [WaylandClientId] for this client.
    pub fn id(&self) -> Box<WaylandClientId> {
        Box::new(WaylandClientId::new(self.client.id()))
    }

    pub fn socket_fd(&self) -> Result<i32, Box<dyn std::error::Error>> {
        self.client
            .get_data::<ClientState>()
            .map(|state| state.fd())
            .ok_or_else(|| "Failed to get client state".into())
    }

    /// Whether the client has been disconnected (and its objects are being,
    /// or have been, destroyed).
    pub fn is_disconnected(&self) -> bool {
        self.client
            .get_data::<ClientState>()
            .is_none_or(ClientState::is_disconnected)
    }

    /// Retrieve the name of the client process, if available.
    ///
    /// This reads `/proc/{pid}/comm` to get the process name.
    pub fn name(&self) -> Result<String, Box<dyn std::error::Error>> {
        let pid = self.pid()?;
        let name = std::fs::read_to_string(format!("/proc/{pid}/comm"))
            .map(|s| s.trim_end().to_string())
            .map_err(|e| format!("Failed to read client name: {e}"))?;
        Ok(name)
    }

    /// Clone this client into a new [Box].
    pub fn clone_box(&self) -> Box<WaylandClient> {
        Box::new(self.clone())
    }

    /// Access the underlying [Client].
    ///
    /// Used by generated server-side factories to create resources on behalf of
    /// this client (see [Client::create_resource]).
    pub(crate) fn inner_client(&self) -> &Client {
        &self.client
    }

    /// Access the underlying [DisplayHandle].
    ///
    /// Used by generated server-side factories when creating resources.
    pub(crate) fn display_handle(&self) -> &DisplayHandle {
        &self.handle
    }

    /// Kill this client with a protocol error.
    ///
    /// This will disconnect the client, sending the protocol error as the reason.
    pub fn kill(&self, object_id: u32, code: u32, message: &CxxString) {
        let error = ProtocolError {
            code,
            object_id,
            // Not part of the Wayland wire protocol (wl_display.error only sends
            // object_id, code, and message), so an empty string is sufficient here.
            // It is only used for local debug logging and cannot be derived from
            // object_id alone, so we leave it empty rather than plumb it from C++.
            object_interface: String::new(),
            message: message.to_string(),
        };
        self.client.kill(&self.handle, error);
    }
}

/// An opaque ID for the WaylandClient.
///
/// This is useful when a client is removed because we cannot resolve
/// a WaylandClient from a raw [ClientId]. Instead, the C++ side of things
/// can use [WaylandClient::equals] to check if this id matches one of their
/// clients.
pub struct WaylandClientId {
    id: ClientId,
}

impl WaylandClientId {
    pub fn new(id: ClientId) -> WaylandClientId {
        WaylandClientId { id }
    }

    /// Check if this id is the same as the other id.
    #[expect(clippy::borrowed_box, reason = "opaque type for FFI")]
    pub fn equals(&self, id: &Box<WaylandClientId>) -> bool {
        self.id == id.id
    }
}
