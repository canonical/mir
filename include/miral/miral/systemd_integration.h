/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 or 3 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef MIRAL_SYSTEMD_INTEGRATION_H
#define MIRAL_SYSTEMD_INTEGRATION_H

namespace mir { class Server; }

namespace miral
{
/// Integrates a compositor with the systemd user session.
///
/// When enabled with `--systemd=1`, publishes the compositor's
/// display socket names to the systemd user manager and sends the
/// service readiness notification.
///
/// \remark Since MirAL 6.2
class SystemdIntegration
{
public:
    SystemdIntegration();
    ~SystemdIntegration();

    void operator()(mir::Server& server) const;

private:
    void notify_started(mir::Server& server) const;
};

}

#endif // MIRAL_SYSTEMD_INTEGRATION_H
